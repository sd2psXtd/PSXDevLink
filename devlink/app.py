"""Application protocol, host client and in-memory simulated launcher.

One link payload is one application packet: a 12-byte header (u16 command,
u8 kind, u8 status, u32 request ID, u32 run ID) and up to MAX_BODY bytes.
Requests get exactly one response with the same command, request ID and
run ID. Events get none. See docs/protocol.md.
"""
from dataclasses import dataclass
import secrets
import struct
import time
import zlib

from .frame import PAYLOAD_SIZE

HEADER = struct.Struct('<HBBII')
MAX_BODY = PAYLOAD_SIZE - HEADER.size  # 223
GET_INFO, PING, GET_STATUS = 1, 2, 3
BEGIN, DATA, END, ABORT, EXECUTE, RESET = range(0x100, 0x106)
TTY_OUT, TTY_IN = 0x200, 0x201
MAX_SIMULATED_UPLOAD = 16 * 1024 * 1024
REQUEST, RESPONSE, EVENT = 0, 1, 2
OK, NOT_SUPPORTED, INVALID, BUSY, WRONG_STATE, CHECKSUM = range(6)
STATUS_NAMES = {OK: 'OK', NOT_SUPPORTED: 'NOT_SUPPORTED', INVALID: 'INVALID', BUSY: 'BUSY',
                WRONG_STATE: 'WRONG_STATE', CHECKSUM: 'CHECKSUM'}
TARGETS = {'ps1': 1, 'ee': 2, 'iop': 3}
TARGET_BY_SUFFIX = {'.exe': 'ps1', '.psx': 'ps1', '.elf': 'ee', '.irx': 'iop'}
DATA_STEP = MAX_BODY - 4  # file bytes per UPLOAD_DATA (u32 offset first)


class DevLinkError(Exception):
    """The console answered with a non-OK status."""
    def __init__(self, command, status):
        super().__init__('command 0x%04x failed: %s' % (command, STATUS_NAMES.get(status, status)))
        self.command, self.status = command, status


@dataclass(frozen=True)
class Packet:
    command: int
    kind: int = REQUEST
    status: int = OK
    request_id: int = 0
    run_id: int = 0
    body: bytes = b''

    def encode(self):
        if len(self.body) > MAX_BODY:
            raise ValueError('application body exceeds %d bytes' % MAX_BODY)
        if self.kind not in (REQUEST, RESPONSE, EVENT):
            raise ValueError('invalid packet kind')
        return HEADER.pack(self.command, self.kind, self.status, self.request_id, self.run_id) + self.body

    @classmethod
    def decode(cls, raw):
        if not HEADER.size <= len(raw) <= HEADER.size + MAX_BODY:
            raise ValueError('invalid application packet length')
        packet = cls(*HEADER.unpack_from(raw), raw[HEADER.size:])
        if packet.kind not in (REQUEST, RESPONSE, EVENT):
            raise ValueError('invalid packet kind')
        return packet


def encode_arguments(arguments):
    args = tuple(arguments)
    if any('\0' in arg for arg in args):
        raise ValueError('argument contains NUL')
    encoded = b''.join(arg.encode('utf-8') + b'\0' for arg in args)
    if len(encoded) > MAX_BODY:
        raise ValueError('arguments exceed %d encoded bytes' % MAX_BODY)
    return encoded


class Client:
    """Application client over a devlink.connection.Connection."""

    def __init__(self, connection):
        self.connection = connection

    def request(self, command, body=b'', run_id=0, timeout=None, *, generation=None):
        if command in (BEGIN, EXECUTE, RESET, ABORT):
            deadline = time.monotonic() + (self.connection.timeout if timeout is None else timeout)
            if generation is None:
                generation = self.connection.wait_generation(timeout)
            challenge = secrets.token_bytes(8)
            # A matching echo proves the console answered on this generation.
            if self._request(PING, challenge, 0, deadline - time.monotonic(), generation) != challenge:
                raise ConnectionError('DevLink console did not echo the liveness probe')
            timeout = deadline - time.monotonic()
        return self._request(command, body, run_id, timeout, generation)

    def _request(self, command, body, run_id, timeout, generation):
        response = self.connection.request(Packet(command, REQUEST, OK, 0, run_id, bytes(body)),
                                           timeout=timeout, generation=generation)
        if response.status != OK:
            raise DevLinkError(command, response.status)
        return response.body

    def event(self, command, body=b'', run_id=0, *, generation=None):
        self.connection.send(Packet(command, EVENT, OK, 0, run_id, bytes(body)), generation=generation)

    def tty_write(self, data):
        for offset in range(0, len(data), MAX_BODY):
            self.event(TTY_IN, data[offset:offset + MAX_BODY])

    def upload(self, data, target=1, run_id=1, progress=None, *, generation=None):
        """BEGIN, streamed DATA events, END. The link and USB backpressure pace
        the stream; END confirms length and CRC. progress(sent, total)."""
        self._upload(data, target, run_id, progress, generation)

    def _upload(self, data, target, run_id, progress, generation=None):
        if not 0 < run_id <= 0xffffffff:
            raise ValueError('run ID must be nonzero u32')
        if target not in (1, 2, 3) or len(data) > 0xffffffff:
            raise ValueError('invalid target or file size')
        if generation is None:
            generation = self.connection.wait_generation()
        self.request(BEGIN, struct.pack('<BII', target, len(data), zlib.crc32(data)), run_id,
                     generation=generation)
        for offset in range(0, len(data), DATA_STEP):
            chunk = data[offset:offset + DATA_STEP]
            self.event(DATA, struct.pack('<I', offset) + chunk, run_id, generation=generation)
            if progress:
                progress(offset + len(chunk), len(data))
        self.request(END, run_id=run_id, timeout=max(self.connection.timeout, 30.0),
                     generation=generation)
        return generation

    def deploy(self, data, target=1, run_id=1, arguments=(), progress=None):
        encoded = encode_arguments(arguments)
        generation = self._upload(data, target, run_id, progress)
        return self.request(EXECUTE, encoded, run_id, generation=generation)


class SimulatedLauncher:
    """One bounded upload at a time; EXECUTE only records simulated execution.
    Returns the response payload, or None for events. TTY_IN is echoed back
    as TTY_OUT (see `outbox`)."""
    def __init__(self, max_upload=MAX_SIMULATED_UPLOAD):
        if max_upload < 0:
            raise ValueError('negative upload limit')
        self.max_upload = max_upload
        self.run_id = 0
        self.target = 0
        self.size = self.crc = 0
        self.data = bytearray()
        self.failed = False
        self.state = 0  # idle=0, receiving=1, ready=2, simulated execution=3
        self.arguments = []
        self.outbox = []

    def __call__(self, raw):
        p = Packet.decode(raw)
        if p.kind == EVENT:
            self._event(p)
            return None
        status, body = self._handle(p)
        return Packet(p.command, RESPONSE, status, p.request_id, p.run_id, body).encode()

    def _event(self, p):
        if p.command == TTY_IN:
            self.outbox.append(Packet(TTY_OUT, EVENT, body=p.body).encode())
        elif p.command == DATA:
            status, _ = self._data(p)
            if status != OK and self.state == 1 and p.run_id == self.run_id:
                self.failed = True

    def _data(self, p):
        if not p.run_id or p.run_id != self.run_id or self.state != 1:
            return WRONG_STATE, b''
        if len(p.body) < 5:
            return INVALID, b''
        offset = struct.unpack_from('<I', p.body)[0]
        if offset != len(self.data) or len(self.data) + len(p.body) - 4 > self.size:
            return INVALID, b''
        self.data.extend(p.body[4:])
        return OK, struct.pack('<I', len(self.data))

    def _handle(self, p):
        if p.status != OK:
            return INVALID, b''
        if p.command == GET_INFO:
            if p.body:
                return INVALID, b''
            return OK, b'PSX DevLink simulator; protocol=1; targets=PS1,EE,IOP; execution=simulated'
        if p.command == PING:
            return OK, p.body
        if p.command == GET_STATUS:
            if p.body:
                return INVALID, b''
            return OK, struct.pack('<BBII', self.state, self.target, self.size, len(self.data))
        if p.command == BEGIN:
            if not p.run_id or len(p.body) != 9:
                return INVALID, b''
            if self.state == 1:
                return BUSY, b''
            target, size, crc = struct.unpack('<BII', p.body)
            if target not in (1, 2, 3) or size > self.max_upload:
                return INVALID, b''
            self.target, self.size, self.crc = target, size, crc
            self.run_id, self.state, self.data, self.arguments = p.run_id, 1, bytearray(), []
            self.failed = False
            return OK, b''
        if p.command == RESET:
            if p.body:
                return INVALID, b''
            self.state, self.run_id, self.target, self.size, self.crc = 0, 0, 0, 0, 0
            self.data.clear()
            self.arguments = []
            return OK, b''
        if p.command in (DATA, END, ABORT, EXECUTE):
            if not p.run_id or p.run_id != self.run_id:
                return WRONG_STATE, b''
            if p.command == ABORT:
                if p.body:
                    return INVALID, b''
                self.state, self.run_id, self.target, self.size, self.crc = 0, 0, 0, 0, 0
                self.data.clear()
                self.arguments = []
                return OK, b''
            if p.command == DATA:
                return self._data(p)
            if p.command == END:
                if self.state != 1:
                    return WRONG_STATE, b''
                if p.body or self.failed or len(self.data) != self.size:
                    return INVALID, b''
                if zlib.crc32(self.data) != self.crc:
                    return CHECKSUM, b''
                self.state = 2
                return OK, b''
            if self.state != 2:
                return WRONG_STATE, b''
            if p.body and not p.body.endswith(b'\0'):
                return INVALID, b''
            try:
                args = p.body[:-1].decode('utf-8').split('\0') if p.body else []
            except UnicodeDecodeError:
                return INVALID, b''
            self.arguments, self.state = args, 3
            return OK, b'SIMULATED execution only; no code was executed'
        return NOT_SUPPORTED, b''
