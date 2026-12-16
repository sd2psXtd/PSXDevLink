import base64
import threading
import unittest
from unittest.mock import patch

from devlink.app import ABORT, BEGIN, DATA, DATA_STEP, END, EXECUTE, PING, RESET, RESPONSE, Client, Packet
from devlink.connection import Connection
from devlink.daemon import Daemon
from devlink.usb import Decoder, Record, USBKind, link_payload


class ScriptedStream:
    def __init__(self):
        self.closed = threading.Event()
        self.decoder = Decoder()
        self.packets = []
        self.on_packet = None
        self.write_limit = None

    def read(self, size):
        self.closed.wait()
        return b''

    def write(self, data):
        count = self.write_limit(data) if self.write_limit is not None else len(data)
        for record in self.decoder.feed(data[:count]):
            packet = Packet.decode(record.payload)
            self.packets.append(packet)
            if self.on_packet:
                self.on_packet(packet)
        return count

    def close(self):
        self.closed.set()


class HostConnectionTests(unittest.TestCase):
    SESSION = 23

    def setUp(self):
        self.stream = ScriptedStream()
        with patch('devlink.connection.secrets.randbelow', return_value=0xfffffffe):
            self.connection = Connection(self.stream, timeout=0.1)
        self.addCleanup(self.connection.close)
        self.client = Client(self.connection)
        self.announce(True)

    def announce(self, up, rx_max=235):
        self.connection._dispatch(Record(USBKind.LINK, link_payload(up, self.SESSION, rx_max)))

    def reconnect(self):
        self.announce(False)
        self.announce(True)

    def respond(self, packet, body=None):
        response = Packet(packet.command, RESPONSE, request_id=packet.request_id,
                          run_id=packet.run_id, body=packet.body if body is None else body)
        self.connection._dispatch(Record(USBKind.DATA, response.encode()))

    def test_same_id_reconnect_invalidates_pending_request(self):
        def respond_after_reconnect(packet):
            self.reconnect()
            self.respond(packet)

        self.stream.on_packet = respond_after_reconnect
        with self.assertRaises(ConnectionError):
            self.client.request(PING, b'old')
        self.stream.on_packet = self.respond
        self.assertEqual(self.client.request(PING, b'new'), b'new')
        self.assertEqual([packet.request_id for packet in self.stream.packets], [0xffffffff, 1])

    def test_reset_preserves_reply_before_fast_same_id_reconnect(self):
        def reply_and_reset(packet):
            self.respond(packet)
            if packet.command == RESET:
                self.reconnect()

        self.stream.on_packet = reply_and_reset
        generation = self.connection.wait_generation()
        self.client.request(RESET, generation=generation)
        self.assertNotEqual(self.connection.wait_generation_change(generation), generation)
        self.assertEqual(self.connection.wait_link(), self.SESSION)

    def test_repeated_up_does_not_invalidate_request(self):
        def announce_and_respond(packet):
            self.announce(True, rx_max=100)
            self.respond(packet)

        self.stream.on_packet = announce_and_respond
        self.assertEqual(self.client.request(PING, b'unchanged'), b'unchanged')

    def test_upload_stops_sending_after_progress_callback_reconnects(self):
        self.stream.on_packet = self.respond
        with self.assertRaises(ConnectionError):
            self.client.upload(bytes(DATA_STEP + 1), progress=lambda *_: self.reconnect())
        self.assertEqual([packet.command for packet in self.stream.packets], [PING, BEGIN, DATA])

    def test_deploy_suppresses_execute_after_end_reply_and_reconnect(self):
        def respond_and_finish(packet):
            self.respond(packet)
            if packet.command == END:
                self.reconnect()

        self.stream.on_packet = respond_and_finish
        with self.assertRaises(ConnectionError):
            self.client.deploy(b'')
        self.assertEqual([packet.command for packet in self.stream.packets], [PING, BEGIN, END])

    def test_broker_multipart_upload_stops_after_reconnect(self):
        self.stream.on_packet = self.respond
        daemon = Daemon('unused.sock', self.connection)
        daemon.dispatch({'op': 'upload_begin', 'target': 1, 'size': 1, 'crc32': 0, 'run_id': 3})
        self.reconnect()
        with self.assertRaises(ConnectionError):
            daemon.dispatch({'op': 'upload_data', 'offset': 0,
                             'data': base64.b64encode(b'a').decode(), 'run_id': 3})
        self.assertEqual([packet.command for packet in self.stream.packets], [PING, BEGIN])

    def test_mismatched_probe_prevents_side_effects(self):
        self.stream.on_packet = lambda packet: self.respond(packet, b'old reply')
        for command in (BEGIN, EXECUTE, RESET, ABORT):
            with self.subTest(command=command), self.assertRaisesRegex(ConnectionError, 'echo'):
                self.client.request(command)
        self.assertEqual([packet.command for packet in self.stream.packets], [PING] * 4)

    def test_reconnect_after_probe_prevents_side_effect(self):
        def echo_and_reconnect(packet):
            self.respond(packet)
            self.reconnect()

        self.stream.on_packet = echo_and_reconnect
        with self.assertRaises(ConnectionError):
            self.client.request(RESET)
        self.assertEqual([packet.command for packet in self.stream.packets], [PING])

    def test_zero_writes_time_out_and_partial_record_is_discarded(self):
        def write_without_delimiter(data):
            return len(data) - 1

        self.stream.on_packet = self.respond
        self.stream.write_limit = write_without_delimiter
        with self.assertRaisesRegex(TimeoutError, 'serial write timed out'):
            self.client.request(PING, b'incomplete', timeout=0.025)
        self.assertFalse(self.stream.packets)
        self.stream.write_limit = None
        self.assertEqual(self.client.request(PING, b'complete'), b'complete')
        self.assertEqual([packet.body for packet in self.stream.packets], [b'complete'])


if __name__ == '__main__':
    unittest.main()
