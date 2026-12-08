"""Host side of the DevLink data port.

A Connection owns one byte stream (the adapter's data CDC port or the
simulator) and a reader thread that decodes USB records:

- LINK records update `link` (up, console session, console receive limit).
  The adapter sends one first after the port opens and one on every change.
  A new console session (console reset, new program) does not close the
  connection; requests waiting on the old session fail.
- RESPONSE packets complete the matching request. Responses nobody waits for
  (from before this connection, or a previous session) are dropped.
- Everything else (TTY output, console events and requests) goes to `on_packet`,
  or to the `packets` queue when no handler is set.

While no host has the port open, the adapter keeps the console's output and
delivers it when a host connects, as a USB Gecko does.
"""

import queue
import threading
import time

from .app import EVENT, REQUEST, RESPONSE, Packet
from .usb import Decoder, Record, USBKind, parse_link

_DTR_RESET_SECONDS = 0.15


def open_serial(port, timeout=5.0):
    """Open a DevLink data port: DTR stays low until stale input is flushed;
    the adapter announces the link once DTR rises."""
    try:
        import serial
    except ImportError as error:
        raise OSError('serial support requires pyserial (pip install pyserial==3.5)') from error
    stream = serial.Serial(port=None, baudrate=115200, timeout=0.05, write_timeout=timeout,
                           exclusive=True)
    stream.port = port
    stream.dtr = False
    stream.rts = False
    try:
        stream.open()
        time.sleep(_DTR_RESET_SECONDS)
        stream.reset_input_buffer()
        stream.dtr = True
    except BaseException:
        stream.close()
        raise
    return stream


class Connection:
    def __init__(self, stream, *, timeout=5.0, on_packet=None, on_link=None):
        if timeout <= 0:
            raise ValueError('timeout must be positive')
        self.stream = stream
        self.timeout = timeout
        self.on_packet = on_packet
        self.on_link = on_link
        self.packets = queue.Queue()
        self.link = None          # (up, session, rx_max) once announced
        self.errors = 0           # undecodable records
        self._cond = threading.Condition()
        self._waiting = {}        # request ID -> (session, response or None)
        self._next_id = 0
        self._write_lock = threading.Lock()
        self._closed = False
        self._failure = None
        self._reader = threading.Thread(target=self._read_loop, name='devlink-reader', daemon=True)
        self._reader.start()

    @classmethod
    def open(cls, port, timeout=5.0, **kwargs):
        return cls(open_serial(port, timeout), timeout=timeout, **kwargs)

    # ------------------------------------------------------------------ reader

    def _read_loop(self):
        decoder = Decoder()
        try:
            while not self._closed:
                waiting = getattr(self.stream, 'in_waiting', 0)
                chunk = self.stream.read(max(1, min(waiting, 4096)))
                if not chunk:
                    continue
                for record in decoder.feed(chunk):
                    self._dispatch(record)
                self.errors = decoder.errors
        except Exception as error:  # port gone, closed under us
            with self._cond:
                if not self._closed:
                    self._failure = error
                self._cond.notify_all()

    def _dispatch(self, record):
        if record.kind == USBKind.LINK:
            link = parse_link(record.payload)
            with self._cond:
                self.link = link
                self._cond.notify_all()
            if self.on_link:
                self.on_link(*link)
            return
        try:
            packet = Packet.decode(record.payload)
        except ValueError:
            self.errors += 1
            return
        if packet.kind == RESPONSE:
            with self._cond:
                entry = self._waiting.get(packet.request_id)
                if entry and entry[1] is None and entry[2] == packet.command:
                    self._waiting[packet.request_id] = (entry[0], packet, entry[2])
                    self._cond.notify_all()
            return
        if self.on_packet:
            self.on_packet(packet)
        else:
            self.packets.put(packet)

    # ------------------------------------------------------------------ state

    def _check(self):
        if self._failure is not None:
            raise ConnectionError('DevLink port failed: %s' % self._failure)
        if self._closed:
            raise ConnectionError('DevLink connection is closed')

    @property
    def session(self):
        link = self.link
        return link[1] if link and link[0] else 0

    def wait_link(self, timeout=None):
        """Wait until the console link is up; return the session."""
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        with self._cond:
            while not (self.link and self.link[0]):
                self._check()
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('DevLink console link is not up')
                self._cond.wait(remaining)
            return self.link[1]

    def wait_session_change(self, session, timeout=None):
        """Wait until the link is up with a session other than `session`."""
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        with self._cond:
            while not (self.link and self.link[0] and self.link[1] != session):
                self._check()
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise TimeoutError('DevLink console did not start a new session')
                self._cond.wait(remaining)
            return self.link[1]

    # ------------------------------------------------------------------ writing

    def send(self, packet, timeout=None):
        """Send one packet (request ID kept as given) once the link is up."""
        self.wait_link(timeout)
        wire = Record(USBKind.DATA, packet.encode()).encode()
        with self._write_lock:
            self._check()
            offset = 0
            while offset < len(wire):
                count = self.stream.write(wire[offset:])
                if not isinstance(count, int) or count < 0:
                    raise OSError('invalid serial write result')
                offset += count

    def request(self, packet, timeout=None):
        """Send a request (a fresh request ID is assigned) and wait for its
        response packet. Fails if the console session changes meanwhile."""
        timeout = self.timeout if timeout is None else timeout
        session = self.wait_link(timeout)
        with self._cond:
            self._next_id = self._next_id % 0xffffffff + 1
            request_id = self._next_id
            self._waiting[request_id] = (session, None, packet.command)
        try:
            self.send(Packet(packet.command, REQUEST, 0, request_id, packet.run_id, packet.body),
                      timeout)
            deadline = time.monotonic() + timeout
            with self._cond:
                while True:
                    self._check()
                    _, response, _ = self._waiting[request_id]
                    if response is not None:
                        if response.run_id != packet.run_id:
                            raise ValueError('response does not match request')
                        return response
                    if not (self.link and self.link[0] and self.link[1] == session):
                        raise ConnectionError('DevLink console session ended during request')
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        raise TimeoutError('DevLink request 0x%04x timed out' % packet.command)
                    self._cond.wait(remaining)
        finally:
            with self._cond:
                self._waiting.pop(request_id, None)

    def next_packet(self, timeout=None):
        """Next unsolicited packet (without on_packet), or None on timeout."""
        try:
            return self.packets.get(timeout=self.timeout if timeout is None else timeout)
        except queue.Empty:
            self._check()
            return None

    def close(self):
        with self._cond:
            self._closed = True
            self._cond.notify_all()
        try:
            self.stream.close()
        finally:
            if self._reader is not threading.current_thread():
                self._reader.join(1.0)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


__all__ = ['Connection', 'open_serial', 'EVENT', 'REQUEST', 'RESPONSE']
