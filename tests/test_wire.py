from pathlib import Path
import struct
import unittest
import zlib

from devlink.app import Client, SimulatedLauncher, GET_STATUS, PING
from devlink.frame import ACK_VALID, Frame, Kind, PAYLOAD_SIZE, peek_length
from devlink.link import Link
from devlink.simulator import SimulatedStream, simulated_connection
from devlink.connection import Connection
from devlink.usb import Decoder, MAX_WIRE, Record, USBKind


class WireTests(unittest.TestCase):
    def test_golden(self):
        rows = Path(__file__).with_name("golden.txt").read_text().splitlines()
        self.assertEqual(len(rows), 10)
        for line in rows:
            layer, name, hex_wire = line.split()
            with self.subTest(name=name):
                wire = bytes.fromhex(hex_wire)
                if layer == "SIO":
                    self.assertEqual(peek_length(wire), len(wire))
                    self.assertEqual(Frame.decode(wire).encode(wire[0]), wire)
                else:
                    decoder = Decoder()
                    for byte in wire[:-1]:
                        self.assertEqual(decoder.feed(bytes((byte,))), [])
                    result = decoder.feed(wire[-1:])
                    self.assertEqual([item.encode() for item in result], [wire])

    def test_padding_and_prefix(self):
        wire = bytearray(Frame(Kind.DATA, 1, payload=b"ok").encode())
        wire[0] = 0
        self.assertEqual(Frame.decode(bytes(wire) + b"\xa5" * 30).payload, b"ok")
        with self.assertRaises(ValueError):
            Frame.decode(bytes(wire[:-1]))
        wire[-1] ^= 1
        with self.assertRaisesRegex(ValueError, "CRC"):
            Frame.decode(bytes(wire))

    def test_usb_corruption_and_recovery(self):
        stream = Decoder()
        expected = Record(USBKind.DATA, b"complete")
        wire = expected.encode()
        corrupt = wire[:-2] + bytes((wire[-2] % 255 + 1, 0))
        garbage = bytes((1,)) * (MAX_WIRE + 5) + b"\0"
        self.assertEqual(stream.feed(garbage + corrupt + b"\0" + wire), [expected])
        self.assertEqual(stream.errors, 2)

    def test_deploy_with_aborted_and_corrupted_exchanges(self):
        seen = {"aborted": 0, "corrupted": 0}

        def fault(poll, console, adapter):
            if poll % 11 == 5:
                seen["aborted"] += 1
                return None
            if adapter[4] == Kind.DATA and poll % 7 == 3:
                seen["corrupted"] += 1
                adapter = adapter[:-1] + bytes((adapter[-1] ^ 1,))
            if console[4] == Kind.DATA and poll % 5 == 1:
                seen["corrupted"] += 1
                console = console[:20] + bytes((console[20] ^ 1,)) + console[21:]
            return console, adapter

        launcher = SimulatedLauncher()
        with simulated_connection(launcher, fault=fault) as connection:
            client = Client(connection)
            source = bytes(range(256)) * 64
            self.assertIn(b"SIMULATED", client.deploy(source, run_id=41, arguments=("test", "", "one")))
            self.assertEqual(bytes(launcher.data), source)
            self.assertEqual(launcher.arguments, ["test", "", "one"])
            self.assertEqual(struct.unpack("<BBII", client.request(GET_STATUS)), (3, 1, 16384, 16384))
        self.assertTrue(seen["aborted"] and seen["corrupted"])

    def test_streaming_uses_one_exchange_per_frame(self):
        launcher = SimulatedLauncher()
        stream = SimulatedStream(launcher)
        with Connection(stream) as connection:
            client = Client(connection)
            client.request(PING)
            before = stream.polls
            data = bytes(64 * 1024)
            client.upload(data, run_id=3)
            frames = -(-len(data) // 219)
        self.assertLess(stream.polls - before, frames * 1.3 + 20)

    def test_console_session_change(self):
        stream = SimulatedStream(SimulatedLauncher(), session=5)
        with Connection(stream, timeout=2.0) as connection:
            client = Client(connection)
            self.assertEqual(connection.wait_link(), 5)
            self.assertEqual(client.request(PING, b"a"), b"a")
            stream.restart_console(6)
            self.assertEqual(connection.wait_session_change(5), 6)
            self.assertEqual(client.request(PING, b"b"), b"b")

    def test_console_restarts_with_same_seed(self):
        stream = SimulatedStream(SimulatedLauncher(), session=5)
        with Connection(stream, timeout=2.0) as connection:
            client = Client(connection)
            generation = connection.wait_generation()
            self.assertEqual(client.request(PING, b"before"), b"before")
            stream.restart_console(5)
            connection.wait_generation_change(generation)
            self.assertEqual(connection.wait_link(), 5)
            with self.assertRaises(ConnectionError):
                client.request(PING, b"stale", generation=generation)
            self.assertEqual(client.request(PING, b"after"), b"after")

    def test_timeout_without_console(self):
        stream = SimulatedStream(SimulatedLauncher(), fault=lambda *_: None)
        with Connection(stream, timeout=0.3) as connection:
            with self.assertRaises(TimeoutError):
                Client(connection).request(PING)


class LinkTests(unittest.TestCase):
    def test_same_session_hello_restart_and_calibration(self):
        adapter = Link(initiator=False)
        hello = Frame(Kind.HELLO, 9, window=8).encode()
        probe = Frame(Kind.HELLO, 9, window=0).encode()

        def receive(wire):
            self.assertTrue(adapter.complete(adapter.prepare(), wire))

        receive(hello)
        self.assertTrue(adapter.queue(b"queued"))
        receive(hello)  # Retransmitted handshake before data flowed.
        self.assertEqual(adapter.pending, 1)
        receive(Frame(Kind.DATA, 9, payload=b"old", window=8).encode())
        receive(probe)
        self.assertEqual(adapter.pending, 1)
        self.assertEqual(adapter._next_rx, 1)
        receive(hello)
        self.assertTrue(adapter.active)
        self.assertEqual(adapter.pending, 0)
        self.assertEqual(adapter.take(), b"")
        receive(Frame(Kind.DATA, 9, payload=b"new", window=8).encode())
        self.assertEqual(adapter.take(), b"new")

    def test_acknowledged_outbound_data_establishes_session(self):
        adapter = Link(initiator=False)
        hello = Frame(Kind.HELLO, 9, window=8).encode()
        self.assertTrue(adapter.complete(adapter.prepare(), hello))
        self.assertTrue(adapter.complete(adapter.prepare(),
                                         Frame(Kind.IDLE, 9, window=8).encode()))
        self.assertTrue(adapter.queue(b"sent"))
        sent = adapter.prepare()
        self.assertEqual(Frame.decode(sent).kind, Kind.DATA)
        ack = Frame(Kind.ACK, 9, acknowledgement=0, flags=ACK_VALID, window=8).encode()
        self.assertTrue(adapter.complete(sent, ack))
        self.assertTrue(adapter.queue(b"stale"))
        self.assertTrue(adapter.complete(adapter.prepare(), hello))
        self.assertEqual(adapter.pending, 0)

    def test_window_and_receive_limit(self):
        console, adapter = Link(initiator=True, rx_max=64), Link(initiator=False)
        console.start(9)
        for _ in range(3):
            c, a = console.prepare(), adapter.prepare()
            n = max(len(c), len(a))
            adapter.complete(a, c.ljust(n, b"\0"))
            console.complete(c, a.ljust(n, b"\0"))
        self.assertTrue(console.active and adapter.active)
        self.assertEqual(adapter.peer_max, 64)
        self.assertFalse(adapter.queue(b"x" * 65))
        for _ in range(8):
            self.assertTrue(adapter.queue(b"x" * 64))
        self.assertFalse(adapter.queue(b"x"))


if __name__ == "__main__":
    unittest.main()
