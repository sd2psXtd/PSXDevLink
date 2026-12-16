"""Local, single-connection DevLink broker.

Launch: python -m devlink.daemon --socket /private/path/devlink.sock --simulate
Real mode replaces --simulate with --port EXPLICIT_PORT. The socket directory
must be owned by this user with mode 0700 (created if missing). Frames are a
big-endian u32 length plus <=4096 UTF-8 JSON bytes; one operation per connection.
The daemon owns the data port, so several tools can share one console: it
keeps the console's TTY output (last 1 MiB, read with tty_read and a cursor),
forwards tty_write, and offers run (upload a local file and execute it) as
well as the single upload operations (begin/data/end, data <=219 bytes).
There is no shell/build RPC, debugger, or remote network listener.
"""

import argparse
import base64
import binascii
import json
import math
import os
from pathlib import Path
import signal
import socket
import stat
import struct
import time

from .app import (Client, DevLinkError, GET_INFO, GET_STATUS, PING, BEGIN, DATA, END, ABORT,
                  EXECUTE, TTY_OUT, MAX_BODY, DATA_STEP, TARGETS, encode_arguments)

TTY_BUFFER = 1 << 20

MAX_FRAME = 4096


def _remaining(deadline):
    value = deadline - time.monotonic()
    if value <= 0:
        raise TimeoutError('local DevLink deadline exceeded')
    return value


def _exact(sock, count, deadline):
    chunks = bytearray()
    while len(chunks) < count:
        sock.settimeout(_remaining(deadline))
        chunk = sock.recv(count - len(chunks))
        if not chunk:
            raise ConnectionError('truncated local DevLink frame')
        chunks.extend(chunk)
    return bytes(chunks)


def _receive(sock, deadline):
    size = struct.unpack('!I', _exact(sock, 4, deadline))[0]
    if not 0 < size <= MAX_FRAME:
        raise ValueError('local DevLink frame exceeds limit')
    value = json.loads(_exact(sock, size, deadline))
    if not isinstance(value, dict):
        raise ValueError('expected JSON object')
    return value


def _send(sock, value, deadline):
    raw = json.dumps(value, separators=(',', ':'), allow_nan=False).encode()
    if len(raw) > MAX_FRAME:
        raise ValueError('local DevLink response exceeds limit')
    sock.settimeout(_remaining(deadline))
    sock.sendall(struct.pack('!I', len(raw)) + raw)


def call(path, operation, *, timeout=10.0, **arguments):
    if not math.isfinite(timeout) or timeout <= 0:
        raise ValueError('timeout must be positive and finite')
    deadline = time.monotonic() + timeout
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout)
        sock.connect(str(path))
        _send(sock, dict(op=operation, **arguments), deadline)
        result = _receive(sock, deadline)
    if not result.get('ok'):
        raise ValueError(result.get('error', 'daemon request failed'))
    return result['result']


def _uint(value, bits, nonzero=False):
    if type(value) is not int or not int(nonzero) <= value < 1 << bits:
        raise ValueError('invalid unsigned integer')
    return value


def _binary(value, maximum):
    if not isinstance(value, str) or len(value) > 4 * ((maximum + 2) // 3):
        raise ValueError('invalid base64 data length')
    try:
        result = base64.b64decode(value, validate=True)
    except (ValueError, binascii.Error) as error:
        raise ValueError('invalid base64 data') from error
    if len(result) > maximum:
        raise ValueError('data exceeds operation limit')
    return result


class Daemon:
    def __init__(self, path, connection, *, timeout=5.0):
        if not math.isfinite(timeout) or timeout <= 0:
            raise ValueError('timeout must be positive and finite')
        self.path = Path(path).absolute()
        self.transport, self.client, self.timeout = connection, Client(connection), timeout
        self.tty = bytearray()
        self.tty_start = 0          # absolute offset of tty[0]
        self._upload = None        # (run ID, link generation) of the last multipart BEGIN
        connection.on_packet = self._packet
        self.listener = None
        self.identity = None
        self.closed = False

    def start(self):
        parent = self.path.parent
        parent.mkdir(mode=0o700, parents=False, exist_ok=True)
        info = parent.lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) != 0o700:
            raise ValueError('socket directory must be user-owned with mode 0700')
        listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            listener.bind(str(self.path))  # Never remove an existing socket or file.
            self.identity = self.path.lstat().st_ino
            os.chmod(self.path, 0o600)
            listener.listen(16)
            listener.settimeout(.2)
            self.listener = listener
        except Exception:
            listener.close()
            self.close()
            raise

    def _packet(self, packet):
        if packet.command == TTY_OUT:
            self.tty += packet.body
            excess = len(self.tty) - TTY_BUFFER
            if excess > 0:
                del self.tty[:excess]
                self.tty_start += excess

    def dispatch(self, message):
        op = message.get('op')
        fields = {
            'status': (), 'info': (), 'ping': ('data',), 'link': (),
            'upload_begin': ('target', 'size', 'crc32', 'run_id'),
            'upload_data': ('offset', 'data', 'run_id'),
            'upload_end': ('run_id',), 'upload_abort': ('run_id',),
            'execute': ('run_id', 'arguments'),
            'run': ('path', 'target', 'arguments'),
            'tty_read': ('cursor',), 'tty_write': ('data',),
        }
        if not isinstance(op, str) or op not in fields or set(message) != {'op', *fields[op]}:
            raise ValueError('unknown operation or invalid fields')
        if op == 'link':
            link = self.transport.link
            return {'up': bool(link and link[0]), 'session': link[1] if link else 0}
        if op == 'tty_read':
            cursor = _uint(message['cursor'], 64)
            start = max(cursor, self.tty_start)
            data = bytes(self.tty[start - self.tty_start:start - self.tty_start + 2048])
            return {'data': base64.b64encode(data).decode(), 'cursor': start + len(data),
                    'skipped': start - cursor}
        if op == 'tty_write':
            self.client.tty_write(_binary(message['data'], 2048))
            return {}
        if op == 'run':
            target = TARGETS.get(message['target'])
            if target is None:
                raise ValueError('target must be ps1, ee or iop')
            data = Path(message['path']).read_bytes()
            if len(data) > 16 * 1024 * 1024:
                raise ValueError('upload exceeds 16 MiB broker limit')
            args = message['arguments']
            if not isinstance(args, list) or any(not isinstance(a, str) for a in args):
                raise ValueError('invalid run arguments')
            receipt = self.client.deploy(data, target, 1, args)
            return {'data': base64.b64encode(receipt).decode()}
        run = _uint(message['run_id'], 32, True) if 'run_id' in message else 0
        generation = None
        if op in ('upload_data', 'upload_end', 'upload_abort', 'execute'):
            if self._upload and self._upload[0] == run:
                generation = self._upload[1]
        body = b''
        commands = {'info': GET_INFO, 'status': GET_STATUS, 'ping': PING,
                    'upload_begin': BEGIN, 'upload_data': DATA, 'upload_end': END,
                    'upload_abort': ABORT, 'execute': EXECUTE}
        if op == 'ping':
            body = _binary(message['data'], MAX_BODY)
        elif op == 'upload_begin':
            target = _uint(message['target'], 8)
            if target not in (1, 2, 3):
                raise ValueError('unsupported upload target')
            size = _uint(message['size'], 32)
            if size > 16 * 1024 * 1024:
                raise ValueError('upload exceeds 16 MiB broker limit')
            body = struct.pack('<BII', target, size, _uint(message['crc32'], 32))
            generation = self.transport.wait_generation()
        elif op == 'upload_data':
            chunk = _binary(message['data'], DATA_STEP)
            if not chunk:
                raise ValueError('empty upload chunk')
            self.client.event(DATA, struct.pack('<I', _uint(message['offset'], 32)) + chunk,
                              run, generation=generation)
            return {'data': '', 'simulated': self.simulated}
        elif op == 'execute':
            args = message['arguments']
            if not isinstance(args, list) or any(not isinstance(a, str) for a in args):
                raise ValueError('invalid execute arguments')
            body = encode_arguments(args)
        response = self.client.request(commands[op], body, run, generation=generation)
        if op == 'upload_begin':
            self._upload = run, generation
        return {'data': base64.b64encode(response).decode(), 'simulated': self.simulated}

    @property
    def simulated(self):
        return hasattr(self.transport.stream, 'polls')

    def serve_forever(self):
        if self.listener is None:
            self.start()
        try:
            while not self.closed:
                try:
                    conn, _ = self.listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    if self.closed:
                        break
                    raise
                with conn:
                    deadline = time.monotonic() + self.timeout
                    try:
                        message = _receive(conn, deadline)
                        if message.get('op') == 'run':
                            deadline += 600  # uploads take longer than one request
                        remaining = _remaining(deadline)
                        previous_timeout = self.transport.timeout
                        if message.get('op') != 'run':
                            self.transport.timeout = min(previous_timeout, remaining)
                        try:
                            result = {'ok': True, 'result': self.dispatch(message)}
                        finally:
                            self.transport.timeout = previous_timeout
                    except (OSError, ValueError, UnicodeError, DevLinkError) as error:
                        result = {'ok': False, 'error': str(error)[:512]}
                    try:
                        _send(conn, result, deadline)
                    except OSError:
                        pass
        finally:
            self.close()

    def close(self):
        self.closed = True
        if self.listener is not None:
            self.listener.close()
        if self.identity is not None:
            try:
                if self.path.lstat().st_ino == self.identity:
                    self.path.unlink()
            except FileNotFoundError:
                pass
        close = getattr(self.transport, 'close', None)
        if close:
            close()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--socket', required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--port')
    mode.add_argument('--simulate', action='store_true')
    parser.add_argument('--timeout', type=float, default=5.0)
    args = parser.parse_args(argv)
    if args.simulate:
        from .simulator import simulated_connection
        connection = simulated_connection(timeout=args.timeout)
    else:
        from .connection import Connection
        connection = Connection.open(args.port, timeout=args.timeout)
    daemon = Daemon(args.socket, connection, timeout=args.timeout)

    def shutdown(_signum, _frame):
        raise SystemExit(0)

    previous_handler = signal.signal(signal.SIGTERM, shutdown)
    try:
        daemon.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        signal.signal(signal.SIGTERM, previous_handler)
        daemon.close()


if __name__ == '__main__':
    main()
