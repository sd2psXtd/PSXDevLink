"""Simulated adapter + console behind a serial-port-like byte stream.

SimulatedStream behaves like the adapter's data port: write() takes USB
records from the host, read() returns USB records for the host. Each read
runs SIO exchanges between a console link (driving `handler`, e.g. a
SimulatedLauncher) and an adapter link, with an optional fault hook:

    fault(exchange, console_frame, adapter_frame) -> None (abort) or
        (console_frame, adapter_frame) as received by the other side.
"""

import collections
import threading
import time

from .frame import exchange_length
from .link import Link
from .usb import Decoder, Record, USBKind, link_payload


class SimulatedStream:
    def __init__(self, handler, *, fault=None, session=1, polls_per_read=8, console_rx_max=None):
        self.console = Link(initiator=True)
        if console_rx_max:
            self.console.rx_max = console_rx_max
        self.adapter = Link(initiator=False)
        self.handler = handler
        self.fault = fault
        self.polls = 0
        self.polls_per_read = polls_per_read
        self._decoder = Decoder()
        self._to_console = collections.deque()  # host packets waiting for the adapter link
        self._from_console = collections.deque()  # console packets waiting for the console link
        self._out = bytearray()
        self._lock = threading.Lock()
        self._link = None
        self.closed = False
        self.timeout = 0.05
        self.console.start(session)

    # pyserial-like surface -------------------------------------------------
    @property
    def in_waiting(self):
        return len(self._out)

    def write(self, data):
        with self._lock:
            for record in self._decoder.feed(bytes(data)):
                if record.kind == USBKind.DATA:
                    self._to_console.append(record.payload)
        return len(data)

    def read(self, size=1):
        with self._lock:
            if self.closed:
                raise OSError('simulated port closed')
            for _ in range(self.polls_per_read):
                if self._out:
                    break
                self._poll()
            data = bytes(self._out[:size])
            del self._out[:size]
        if not data:
            time.sleep(0.001)
        return data

    def close(self):
        self.closed = True

    # console side -----------------------------------------------------------
    def restart_console(self, session):
        """Power cycle the console, possibly reusing its previous seed."""
        with self._lock:
            rebooted = Link(initiator=True, rx_max=self.console.rx_max)
            rebooted.start(session)
            self.console = rebooted
            self._from_console.clear()

    def _poll(self):
        starts = self.adapter.starts
        self.polls += 1
        console = self.console.prepare()
        adapter = self.adapter.prepare()
        received = (console, adapter)
        if self.fault:
            received = self.fault(self.polls, console, adapter)
        if received is not None:
            length = max(exchange_length(console, adapter), len(console), len(adapter))
            to_adapter = received[0].ljust(length, b'\0')
            to_console = received[1].ljust(length, b'\0')
            self.adapter.complete(adapter, to_adapter)
            self.console.complete(console, to_console)
        # console program: handle what arrived, send what it produced
        while True:
            payload = self.console.take()
            if not payload:
                break
            result = self.handler(payload)
            if result is not None:
                self._from_console.append(result)
        outbox = getattr(self.handler, 'outbox', None)
        while outbox:
            self._from_console.append(outbox.pop(0))
        while self._from_console and self.console.queue(self._from_console[0]):
            self._from_console.popleft()
        # adapter bridge
        link = (self.adapter.active, self.adapter.session, self.adapter.peer_max)
        if self.adapter.starts != starts:
            self._to_console.clear()
            if self._link and self._link[0]:
                self._out += Record(USBKind.LINK, link_payload(False, 0, 0)).encode()
                self._link = None
        if link != self._link:
            self._link = link
            self._out += Record(USBKind.LINK, link_payload(*link)).encode()
        while self._to_console and self.adapter.queue(self._to_console[0]):
            self._to_console.popleft()
        while True:
            payload = self.adapter.take()
            if not payload:
                break
            self._out += Record(USBKind.DATA, payload).encode()


def simulated_connection(handler=None, **kwargs):
    """A Connection over a SimulatedStream (a SimulatedLauncher by default)."""
    from .app import SimulatedLauncher
    from .connection import Connection
    timeout = kwargs.pop('timeout', 5.0)
    stream = SimulatedStream(handler or SimulatedLauncher(), **kwargs)
    return Connection(stream, timeout=timeout)
