"""Canonical SIO frame encoding shared by PS1 and PS2 (see docs/protocol.md)."""

from dataclasses import dataclass
from enum import IntEnum
import struct
import zlib

HEADER_SIZE = 17          # prefix + header
CRC_SIZE = 4
OVERHEAD = HEADER_SIZE + CRC_SIZE
FRAME_MAX = 256
PAYLOAD_SIZE = FRAME_MAX - OVERHEAD   # 235
LENGTH_OFFSET = 13
LENGTH_KNOWN = LENGTH_OFFSET + 2
HELLO_PAYLOAD = 2
SIO_ID = 0x8D
TURNAROUND = 0xFF
VERSION = 1
ACK_VALID = 1

_HEADER = struct.Struct("<2sBBIHHHBB")
_CRC = struct.Struct("<I")


class Kind(IntEnum):
    IDLE = 0
    HELLO = 1
    DATA = 2
    ACK = 3
    RESET = 4


def peek_length(wire):
    """Frame length announced by a frame's first bytes, or 0."""
    if len(wire) < LENGTH_KNOWN or wire[1:3] != b"DL" or wire[3] != VERSION:
        return 0
    length = wire[LENGTH_OFFSET] | wire[LENGTH_OFFSET + 1] << 8
    return 0 if length > PAYLOAD_SIZE else OVERHEAD + length


def exchange_length(a, b):
    """PS1 exchange length for two frames: the longer one."""
    return max(peek_length(a), peek_length(b))


@dataclass(frozen=True)
class Frame:
    kind: Kind = Kind.IDLE
    session: int = 0
    sequence: int = 0
    acknowledgement: int = 0
    flags: int = 0
    window: int = 0
    payload: bytes = b""

    def _validate(self):
        if self.kind not in tuple(Kind) or not 0 <= self.session <= 0xFFFFFFFF:
            raise ValueError("invalid frame kind or session")
        if not (0 <= self.sequence <= 0xFFFF and 0 <= self.acknowledgement <= 0xFFFF):
            raise ValueError("invalid sequence or acknowledgement")
        if not 0 <= self.window <= 0xFF:
            raise ValueError("invalid window")
        if self.flags & ~ACK_VALID or (not self.flags & ACK_VALID and self.acknowledgement):
            raise ValueError("invalid flags or acknowledgement")
        if len(self.payload) > PAYLOAD_SIZE:
            raise ValueError("payload too long")
        if self.kind == Kind.DATA:
            if not self.session or not self.payload:
                raise ValueError("invalid DATA session or payload size")
            return
        if self.sequence:
            raise ValueError("unexpected control sequence")
        if self.kind == Kind.HELLO:
            if not self.session or self.flags & ACK_VALID or len(self.payload) not in (0, HELLO_PAYLOAD):
                raise ValueError("invalid HELLO")
            return
        if self.payload:
            raise ValueError("unexpected control payload")
        if self.kind == Kind.IDLE and not self.session:
            if self.flags or self.window:
                raise ValueError("unexpected unbound IDLE flags")
            return
        if not self.session:
            raise ValueError("missing session")
        if self.kind == Kind.ACK and not self.flags & ACK_VALID:
            raise ValueError("missing acknowledgement")
        if self.kind == Kind.RESET and (self.flags or self.window):
            raise ValueError("unexpected RESET flags")

    def encode(self, prefix: int = SIO_ID) -> bytes:
        self._validate()
        checked = _HEADER.pack(
            b"DL", VERSION, self.kind, self.session, self.sequence,
            self.acknowledgement, len(self.payload), self.flags, self.window,
        ) + self.payload
        return bytes((prefix,)) + checked + _CRC.pack(zlib.crc32(checked))

    @classmethod
    def decode(cls, wire: bytes):
        """Decode the frame at the start of an exchange; padding is ignored."""
        size = peek_length(wire)
        if not size or len(wire) < size:
            raise ValueError("bad frame header or short exchange")
        checked = wire[1:size - CRC_SIZE]
        if zlib.crc32(checked) != _CRC.unpack_from(wire, size - CRC_SIZE)[0]:
            raise ValueError("bad frame CRC")
        _, _, kind, session, seq, ack, length, flags, window = _HEADER.unpack_from(checked)
        frame = cls(Kind(kind), session, seq, ack, flags, window,
                    bytes(checked[_HEADER.size:_HEADER.size + length]))
        frame._validate()
        return frame
