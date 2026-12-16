"""Host side of the DevLink data port.

A Connection owns one byte stream (the adapter's data CDC port or the
simulator) and a reader thread that decodes USB records:

- LINK records update `link` (up, console session, console receive limit).
  The adapter sends one first after the port opens and one on every change.
  A new console session or a link interruption invalidates pending requests
  without closing the data port.
- RESPONSE packets complete the matching request. Responses nobody waits for
  (from before this connection, or a previous session) are dropped.
- Everything else (TTY output, console events and requests) goes to `on_packet`,
  or to the `packets` queue when no handler is set.

While no host has the port open, the adapter keeps the console's output and
delivers it when a host connects, as a USB Gecko does.
"""

import math
import queue
import secrets
import threading
import time

from .app import EVENT, REQUEST, RESPONSE, Packet
from .usb import MAX_WIRE, Decoder, Record, USBKind, parse_link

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
        if not math.isfinite(timeout) or timeout <= 0:
            raise ValueError('timeout must be positive and finite')
        self.stream = stream
        self.timeout = timeout
        self.on_packet = on_packet
        self.on_link = on_link
        self.packets = queue.Queue()
        self.link = None          # (up, session, rx_max) once announced
        self.errors = 0           # undecodable records
        self._cond = threading.Condition()
        self._generation = 0
        self._waiting = {}        # request ID -> (generation, command, response or None)
        self._next_id = secrets.randbelow(0xffffffff)
        self._write_lock = threading.Lock()
        self._partial_write = False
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
                previous = self.link
                if previous is None or previous[0] != link[0] or (link[0] and previous[1] != link[1]):
                    self._generation += 1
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
                if entry == (self._generation, packet.command, None):
                    self._waiting[packet.request_id] = (self._generation, packet.command, packet)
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

    def _deadline(self, timeout):
        timeout = self.timeout if timeout is None else timeout
        if not math.isfinite(timeout):
            raise ValueError('timeout must be finite')
        return time.monotonic() + timeout

    def _wait_link(self, deadline, *, after_generation=None, after_session=None):
        with self._cond:
            while True:
                self._check()
                if (self.link and self.link[0] and self._generation != after_generation
                        and self.link[1] != after_session):
                    return self.link[1], self._generation
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    if after_generation is not None or after_session is not None:
                        raise TimeoutError('DevLink console did not reconnect')
                    raise TimeoutError('DevLink console link is not up')
                self._cond.wait(remaining)

    def wait_link(self, timeout=None):
        """Wait until the console link is up and return its session ID."""
        return self._wait_link(self._deadline(timeout))[0]

    def wait_session_change(self, session, timeout=None):
        """Wait until the link is up with a session ID other than `session`."""
        return self._wait_link(self._deadline(timeout), after_session=session)[0]

    def wait_generation(self, timeout=None):
        """Wait for the link and return a token that identifies this link lifetime."""
        return self._wait_link(self._deadline(timeout))[1]

    def wait_generation_change(self, generation, timeout=None):
        """Wait for a new link lifetime and return its generation, even if its session ID is reused."""
        return self._wait_link(self._deadline(timeout), after_generation=generation)[1]

    def _check_generation(self, generation):
        self._check()
        if self._generation != generation or not (self.link and self.link[0]):
            raise ConnectionError('DevLink console session ended during operation')

    # ------------------------------------------------------------------ writing

    def _send(self, packet, deadline, generation):
        wire = Record(USBKind.DATA, packet.encode()).encode()
        if not self._write_lock.acquire(timeout=max(0, deadline - time.monotonic())):
            raise TimeoutError('DevLink serial write timed out')
        try:
            if self._partial_write:
                # Overflow and discard any partial record left by an interrupted write.
                wire = b'\x01' * MAX_WIRE + b'\0' + wire
            offset = 0
            while offset < len(wire):
                with self._cond:
                    self._check_generation(generation)
                    if deadline <= time.monotonic():
                        raise TimeoutError('DevLink serial write timed out')
                had_partial_record = self._partial_write
                self._partial_write = True
                count = self.stream.write(wire[offset:])
                if not isinstance(count, int) or not 0 <= count <= len(wire) - offset:
                    raise OSError('invalid serial write result')
                if not count:
                    self._partial_write = had_partial_record
                    with self._cond:
                        self._cond.wait(min(0.001, max(0, deadline - time.monotonic())))
                offset += count
            self._partial_write = False
        finally:
            self._write_lock.release()

    def send(self, packet, timeout=None, *, generation=None):
        """Send one packet on the given link generation, waiting for a link if omitted."""
        deadline = self._deadline(timeout)
        if generation is None:
            _, generation = self._wait_link(deadline)
        self._send(packet, deadline, generation)

    def request(self, packet, timeout=None, *, generation=None):
        """Send with a fresh request ID and wait for a response on the same link generation."""
        deadline = self._deadline(timeout)
        if generation is None:
            _, generation = self._wait_link(deadline)
        with self._cond:
            self._check_generation(generation)
            self._next_id = self._next_id % 0xffffffff + 1
            request_id = self._next_id
            self._waiting[request_id] = (generation, packet.command, None)
        try:
            self._send(Packet(packet.command, REQUEST, 0, request_id, packet.run_id, packet.body),
                       deadline, generation)
            with self._cond:
                while True:
                    _, _, response = self._waiting[request_id]
                    # RESET and EXECUTE can end the link after replying.
                    if response is not None:
                        if response.run_id != packet.run_id:
                            raise ValueError('response does not match request')
                        return response
                    self._check_generation(generation)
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
