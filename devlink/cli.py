"""devlink: send binaries, run them, read and write the console TTY.

The data port is found automatically (the sd2psx DevLink device, serial
number ending in -DL, second serial port); --port names it, --sim uses the
simulator. Examples:

    devlink info
    devlink run hello.exe --arg one --tty     # upload, execute, then show output
    devlink tty                               # console output; typed lines go to the console
    devlink send "hello"                      # one line of TTY input
"""

import argparse
import json
import struct
import sys
import threading
import time
from pathlib import Path

from .app import (Client, DevLinkError, EXECUTE, GET_INFO, GET_STATUS, MAX_SIMULATED_UPLOAD, PING,
                  RESET, TARGET_BY_SUFFIX, TARGETS, TTY_OUT, encode_arguments)
from .connection import Connection

_STATES = {0: 'idle', 1: 'receiving', 2: 'ready', 3: 'running'}


def find_port():
    """The DevLink data port: the highest-numbered port of a -DL device."""
    try:
        from serial.tools import list_ports
    except ImportError as error:
        raise OSError('pyserial is required (pip install pyserial==3.5)') from error
    ports = [p for p in list_ports.comports() if (p.serial_number or '').endswith('-DL')]
    if not ports:
        raise OSError('no DevLink adapter found (is the card in DevLink mode?)')
    serials = {p.serial_number for p in ports}
    if len(serials) > 1:
        raise OSError('several DevLink adapters found, choose one with --port: ' +
                      ', '.join(sorted(p.device for p in ports)))
    data = [p for p in ports if (p.interface or '') == 'PSX DevLink']
    return (data or sorted(ports, key=lambda p: p.device))[-1].device


def _connect(args, on_packet=None):
    if args.sim:
        from .simulator import simulated_connection
        connection = simulated_connection(timeout=args.timeout)
    else:
        connection = Connection.open(args.port or find_port(), timeout=args.timeout)
    connection.on_packet = on_packet
    return connection


def _tty_printer(raw):
    out = sys.stdout.buffer

    def handle(packet):
        if packet.command == TTY_OUT:
            out.write(packet.body)
            out.flush()
        elif not raw:
            sys.stderr.write('[devlink] packet 0x%04x kind %d (%d bytes)\n'
                             % (packet.command, packet.kind, len(packet.body)))
    return handle


def _forward_stdin(client, stop):
    for line in sys.stdin.buffer:
        if stop.is_set():
            break
        try:
            client.tty_write(line)
        except (OSError, TimeoutError) as error:
            sys.stderr.write('[devlink] input not sent: %s\n' % error)


def _monitor(connection, client, seconds, interactive):
    """Show TTY output (and link changes) until Ctrl-C or `seconds`."""
    stop = threading.Event()
    if interactive and sys.stdin.isatty():
        threading.Thread(target=_forward_stdin, args=(client, stop), daemon=True).start()
    last = connection.link
    deadline = time.monotonic() + seconds if seconds else None
    try:
        while deadline is None or time.monotonic() < deadline:
            time.sleep(0.05)
            if connection.link != last:
                last = connection.link
                state = 'up, session %08x' % last[1] if last and last[0] else 'down'
                sys.stderr.write('[devlink] console link %s\n' % state)
            connection._check()
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()


def main(argv=None):
    parser = argparse.ArgumentParser(prog='devlink', description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    where = parser.add_mutually_exclusive_group()
    where.add_argument('--port', help='DevLink data port (default: find it)')
    where.add_argument('--sim', action='store_true', help='use the simulator')
    parser.add_argument('--timeout', type=float, default=5.0, help='request deadline in seconds')
    parser.add_argument('--json', action='store_true', help='machine-readable result')
    sub = parser.add_subparsers(dest='command', required=True)
    sub.add_parser('info', help='loader or program identification')
    sub.add_parser('status', help='upload and execution state')
    sub.add_parser('wait', help='wait until a console is linked')
    ping = sub.add_parser('ping')
    ping.add_argument('message', nargs='?', default='ping')
    for name in ('upload', 'run'):
        transfer = sub.add_parser(name, help='upload a file' + (' and execute it' if name == 'run' else ''))
        transfer.add_argument('file', type=Path)
        transfer.add_argument('--target', choices=TARGETS,
                              help='ps1, ee or iop (default: from the file name, else ps1)')
        transfer.add_argument('--run-id', type=lambda value: int(value, 0), default=1)
        if name == 'run':
            transfer.add_argument('--arg', action='append', default=[])
            transfer.add_argument('--tty', nargs='?', type=float, const=0.0, metavar='SECONDS',
                                  help='then show console output (until Ctrl-C, or SECONDS)')
    sub.add_parser('reset', help='stop the running program and restart the console loader')
    tty = sub.add_parser('tty', help='show console output; typed lines go to the console')
    tty.add_argument('--seconds', type=float, default=0.0, help='stop after SECONDS')
    tty.add_argument('--raw', action='store_true', help='only TTY bytes on stdout')
    send = sub.add_parser('send', help='send TTY input to the console')
    send.add_argument('text')
    send.add_argument('--no-newline', action='store_true')
    args = parser.parse_args(argv)

    printer = _tty_printer(getattr(args, 'raw', False))
    shows_tty = args.command == 'tty' or (args.command == 'run' and args.tty is not None)
    result = {}
    try:
        connection = _connect(args, printer if shows_tty else None)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    client = Client(connection)
    try:
        session = connection.wait_link(max(args.timeout, 10.0) if args.command == 'wait' else args.timeout)
        result['session'] = '%08x' % session
        if args.command == 'info':
            result['info'] = client.request(GET_INFO).decode('utf-8', 'replace')
        elif args.command == 'ping':
            t0 = time.perf_counter()
            reply = client.request(PING, args.message.encode())
            result['ping'] = reply.decode('utf-8', 'replace')
            result['ms'] = round((time.perf_counter() - t0) * 1000, 2)
        elif args.command == 'status':
            state, target, size, received = struct.unpack('<BBII', client.request(GET_STATUS)[:10])
            result.update(state=_STATES.get(state, state), target=target, size=size, received=received)
        elif args.command in ('upload', 'run'):
            data = args.file.read_bytes()
            if len(data) > MAX_SIMULATED_UPLOAD:
                raise ValueError('file exceeds the 16 MiB upload limit')
            target = TARGETS[args.target or TARGET_BY_SUFFIX.get(args.file.suffix.lower(), 'ps1')]
            shown = [-1]

            def progress(done, total):
                pct = done * 100 // max(total, 1)
                if not args.json and sys.stderr.isatty() and pct // 5 != shown[0]:
                    shown[0] = pct // 5
                    sys.stderr.write('\rupload %3d%%' % pct)
                    sys.stderr.flush()

            t0 = time.perf_counter()
            generation = connection.wait_generation()
            client.upload(data, target, args.run_id, progress, generation=generation)
            seconds = time.perf_counter() - t0
            if not args.json and sys.stderr.isatty():
                sys.stderr.write('\r')
            result.update(bytes=len(data), seconds=round(seconds, 2),
                          kib_s=round(len(data) / 1024 / max(seconds, 1e-6), 1))
            if args.command == 'run':
                receipt = client.request(EXECUTE, encode_arguments(args.arg), args.run_id,
                                         generation=generation)
                result['receipt'] = receipt.decode('utf-8', 'replace')
                if args.tty is None:
                    time.sleep(0.25)  # keep the port open until the console takes the ACK
        elif args.command == 'reset':
            generation = connection.wait_generation()
            client.request(RESET, generation=generation)
            if not args.sim:
                connection.wait_generation_change(generation)
        elif args.command == 'send':
            text = args.text.encode() + (b'' if args.no_newline else b'\n')
            client.tty_write(text)
            time.sleep(0.1)
        if not args.json and result:
            for key, value in result.items():
                if key != 'session':
                    sys.stderr.write('%s: %s\n' % (key, value))
        if args.json:
            print(json.dumps(result))
        if shows_tty:
            sys.stderr.write('[devlink] console output (Ctrl-C to stop)\n')
            _monitor(connection, client, args.seconds if args.command == 'tty' else args.tty,
                     interactive=True)
    except (OSError, ValueError, TimeoutError, DevLinkError) as error:
        if args.json:
            print(json.dumps(dict(result, error=str(error))))
            return 1
        sys.stderr.write('devlink: %s\n' % error)
        return 1
    finally:
        connection.close()
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
