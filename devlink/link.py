"""Sliding-window (go-back-N) reference link, mirroring src/link.c."""

from collections import deque

from .frame import ACK_VALID, HELLO_PAYLOAD, PAYLOAD_SIZE, SIO_ID, TURNAROUND, Frame, Kind

SLOTS = 8


def _distance(a, b):
    d = (a - b) & 0xFFFF
    return d - 0x10000 if d & 0x8000 else d


class Link:
    def __init__(self, *, initiator, slots=SLOTS, rx_max=PAYLOAD_SIZE):
        self.initiator = initiator
        self.slots = slots
        self.rx_max = rx_max
        self.starts = 0  # responder sessions, preserved across link resets
        self.reset()

    def reset(self):
        self.session = 0
        self.active = False
        self._hello_reply = False
        self._has_ack = False
        self._established = False
        self.peer_max = PAYLOAD_SIZE
        self.exchanges = 0
        self._tx = deque()            # unacknowledged payloads, oldest = tx_base
        self._tx_base = self._tx_next = self._tx_high = self._tx_limit = 0
        self._sent_at = {}
        self._next_rx = 0
        self._rx = deque()

    def start(self, session):
        if not self.initiator or not 0 < session <= 0xFFFFFFFF or session == self.session:
            raise ValueError("the console must start a fresh nonzero session")
        self.reset()
        self.session = session

    @property
    def pending(self):
        return len(self._tx)

    def tx_free(self):
        return self.slots - len(self._tx) if self.active else 0

    def queue(self, payload):
        if (not self.active or len(self._tx) == self.slots or not payload
                or len(payload) > self.peer_max):
            return False
        self._tx.append(bytes(payload))
        return True

    def take(self):
        return self._rx.popleft() if self._rx else b""

    def prepare(self):
        prefix = SIO_ID if self.initiator else TURNAROUND
        if not self.session:
            return Frame().encode(prefix)
        window = self.slots - len(self._rx)
        if not self.active or self._hello_reply:
            return Frame(Kind.HELLO, self.session, window=window,
                         payload=self.rx_max.to_bytes(2, "little")).encode(prefix)
        kind, flags, ack = Kind.IDLE, 0, 0
        if self._has_ack:
            kind, flags, ack = Kind.ACK, ACK_VALID, (self._next_rx - 1) & 0xFFFF
        offset = _distance(self._tx_next, self._tx_base)
        if 0 <= offset < len(self._tx) and _distance(self._tx_limit, self._tx_next) > 0:
            return Frame(Kind.DATA, self.session, self._tx_next, ack, flags, window,
                         self._tx[offset]).encode(prefix)
        return Frame(kind, self.session, acknowledgement=ack, flags=flags,
                     window=window).encode(prefix)

    def _acknowledge(self, acknowledged):
        nxt = (acknowledged + 1) & 0xFFFF
        released = _distance(nxt, self._tx_base)
        if released <= 0 or released > _distance(self._tx_high, self._tx_base):
            return
        for _ in range(released):
            self._tx.popleft()
        self._tx_base = nxt
        self._established = True
        if _distance(self._tx_next, self._tx_base) < 0:
            self._tx_next = self._tx_base

    def complete(self, sent, incoming):
        """Apply one complete exchange. Skip this call after a partial exchange."""
        self.exchanges += 1
        if sent[4] == Kind.DATA:
            seq = sent[9] | sent[10] << 8
            if 0 <= _distance(seq, self._tx_base) < len(self._tx):
                self._sent_at[seq] = self.exchanges
                if seq == self._tx_next:
                    self._tx_next = (self._tx_next + 1) & 0xFFFF
                if _distance(self._tx_next, self._tx_high) > 0:
                    self._tx_high = self._tx_next
        if sent[4] == Kind.HELLO:
            self._hello_reply = False
        if not self.initiator and incoming[:1] != bytes((SIO_ID,)):
            return False
        try:
            frame = Frame.decode(incoming)
        except ValueError:
            return False
        if frame.kind == Kind.HELLO:
            if not self.initiator:
                restarted = (frame.session == self.session and frame.window
                             and self._established)
                if frame.session != self.session or restarted:
                    self.reset()
                    self.session = frame.session
                    self.starts += 1
                self._hello_reply = True
            elif frame.session != self.session:
                return False
            if not self.active:
                self._tx_limit = (self._tx_base + frame.window) & 0xFFFF
            self.active = True
            self.peer_max = PAYLOAD_SIZE
            if len(frame.payload) == HELLO_PAYLOAD:
                peer = int.from_bytes(frame.payload, "little")
                self.peer_max = peer if 0 < peer < PAYLOAD_SIZE else PAYLOAD_SIZE
            return True
        if self.initiator and frame.kind == Kind.IDLE and not frame.session:
            if self.active:
                self.reset()
            return True
        if not self.active or frame.session != self.session:
            return False
        if frame.kind == Kind.RESET:
            session = self.session
            self.reset()
            if self.initiator:
                self.session = session
            return True
        if frame.flags & ACK_VALID:
            self._acknowledge(frame.acknowledgement)
            self._tx_limit = (frame.acknowledgement + 1 + frame.window) & 0xFFFF
        else:
            self._tx_limit = (self._tx_base + frame.window) & 0xFFFF
        if (frame.kind == Kind.DATA and frame.sequence == self._next_rx
                and len(self._rx) < self.slots and len(frame.payload) <= self.rx_max):
            self._rx.append(frame.payload)
            self._next_rx = (self._next_rx + 1) & 0xFFFF
            self._has_ack = True
            self._established = True
        if (_distance(self._tx_high, self._tx_base) > 0
                and self.exchanges - self._sent_at.get(self._tx_base, 0) >= 2):
            self._tx_next = self._tx_base
        return True
