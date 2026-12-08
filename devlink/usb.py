"""Bounded COBS stream for the dedicated DevLink USB connection."""

from dataclasses import dataclass
from enum import IntEnum
import struct
import zlib

from .frame import PAYLOAD_SIZE

MAX_WIRE = PAYLOAD_SIZE + 9
LINK_SIZE = 7
_LINK = struct.Struct("<BIH")


def link_payload(up, session=0, rx_max=PAYLOAD_SIZE):
    """LINK record body: state, console session, console receive limit."""
    return _LINK.pack(1 if up else 0, session, rx_max)


def parse_link(payload):
    """(up, session, rx_max) from a LINK record body."""
    up, session, rx_max = _LINK.unpack(payload)
    return bool(up), session, rx_max
_HEADER = struct.Struct("<BH")
_CRC = struct.Struct("<I")


class USBKind(IntEnum):
    DATA = 1
    LINK = 2


@dataclass(frozen=True)
class Record:
    kind: USBKind
    payload: bytes

    def _validate(self):
        if self.kind == USBKind.DATA and 0 < len(self.payload) <= PAYLOAD_SIZE:
            return
        if self.kind == USBKind.LINK and len(self.payload) == LINK_SIZE and self.payload[0] <= 1:
            return
        raise ValueError("invalid USB record")

    def encode(self):
        self._validate()
        checked = _HEADER.pack(self.kind, len(self.payload)) + self.payload
        raw = checked + _CRC.pack(zlib.crc32(checked))
        parts = raw.split(b"\0")
        return b"".join(bytes((len(part) + 1,)) + part for part in parts) + b"\0"

    @classmethod
    def decode(cls, encoded):
        if not 0 < len(encoded) < MAX_WIRE or 0 in encoded:
            raise ValueError("invalid COBS packet")
        parts = []
        cursor = 0
        while cursor < len(encoded):
            end = cursor + encoded[cursor]
            if end > len(encoded):
                raise ValueError("truncated COBS run")
            parts.append(encoded[cursor + 1:end])
            cursor = end
        raw = b"\0".join(parts)
        if len(raw) < _HEADER.size + _CRC.size:
            raise ValueError("truncated USB record")
        kind, length = _HEADER.unpack_from(raw)
        checked = raw[:-_CRC.size]
        if length != len(checked) - _HEADER.size:
            raise ValueError("invalid USB record length")
        if zlib.crc32(checked) != _CRC.unpack_from(raw, len(checked))[0]:
            raise ValueError("bad USB CRC")
        record = cls(USBKind(kind), checked[_HEADER.size:])
        record._validate()
        return record


class Decoder:
    def __init__(self):
        self._buffer = bytearray()
        self._discarding = False
        self.errors = 0

    def feed(self, chunk):
        records = []
        for byte in chunk:
            if byte:
                if len(self._buffer) == MAX_WIRE - 1:
                    self._discarding = True
                if not self._discarding:
                    self._buffer.append(byte)
                continue
            if self._discarding:
                self.errors += 1
            elif self._buffer:
                try:
                    records.append(Record.decode(self._buffer))
                except ValueError:
                    self.errors += 1
            self._buffer.clear()
            self._discarding = False
        return records
