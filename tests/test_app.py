import struct
import unittest

from devlink.app import *
from devlink.simulator import simulated_connection


class AppTests(unittest.TestCase):
    def setUp(self):
        self.launcher = SimulatedLauncher(max_upload=4096)
        self.connection = simulated_connection(self.launcher)
        self.client = Client(self.connection)

    def tearDown(self):
        self.connection.close()

    def test_packet_bounds(self):
        self.assertEqual(len(Packet(PING, body=b'x' * MAX_BODY).encode()), 235)
        for raw in (b'', b'x' * 236):
            with self.assertRaises(ValueError):
                Packet.decode(raw)
        with self.assertRaises(ValueError):
            Packet(PING, body=b'x' * (MAX_BODY + 1)).encode()

    def test_deploy(self):
        data = bytes(range(256)) * 10
        self.assertIn(b'SIMULATED', self.client.deploy(data, 3, 99, ['one', 'two']))
        self.assertEqual(self.launcher.data, data)
        self.assertEqual(self.launcher.arguments, ['one', 'two'])
        self.assertEqual(struct.unpack('<BBII', self.client.request(GET_STATUS)), (3, 3, 2560, 2560))

    def test_empty_upload(self):
        self.client.deploy(b'')
        self.assertEqual(self.launcher.state, 3)

    def test_checksum_and_abort(self):
        self.client.request(BEGIN, struct.pack('<BII', 1, 1, 0), 2)
        self.client.event(DATA, struct.pack('<I', 0) + b'x', 2)
        with self.assertRaises(DevLinkError) as caught:
            self.client.request(END, run_id=2)
        self.assertEqual(caught.exception.status, CHECKSUM)
        with self.assertRaises(DevLinkError):
            self.client.request(EXECUTE, run_id=2)
        self.client.request(ABORT, run_id=2)
        self.assertEqual(self.launcher.state, 0)
        self.assertFalse(self.launcher.data)

    def test_streamed_data_error_fails_end(self):
        self.client.request(BEGIN, struct.pack('<BII', 1, 2, 0), 1)
        self.client.event(DATA, struct.pack('<I', 1) + b'x', 1)  # wrong offset
        with self.assertRaises(DevLinkError) as caught:
            self.client.request(END, run_id=1)
        self.assertEqual(caught.exception.status, INVALID)

    def test_invalid_uploads(self):
        with self.assertRaises(ValueError):
            self.client.deploy(b'x', run_id=0)
        with self.assertRaises(DevLinkError):
            self.client.deploy(b'x' * 4097)
        self.client.request(BEGIN, struct.pack('<BII', 1, 2, 0), 1)
        with self.assertRaises(DevLinkError) as caught:
            self.client.request(BEGIN, struct.pack('<BII', 1, 0, 0), 2)
        self.assertEqual(caught.exception.status, BUSY)
        # DATA still works as a request with a response.
        self.assertEqual(self.client.request(DATA, struct.pack('<I', 0) + b'x', 1), struct.pack('<I', 1))

    def test_info_ping_and_unsupported(self):
        self.assertIn(b'simulator', self.client.request(GET_INFO))
        self.assertEqual(self.client.request(PING, b'hello' * 40), b'hello' * 40)
        with self.assertRaises(DevLinkError) as caught:
            self.client.request(TTY_OUT)
        self.assertEqual(caught.exception.status, NOT_SUPPORTED)

    def test_tty_round_trip(self):
        self.client.tty_write(b'x' * 500)
        received = b''
        while len(received) < 500:
            packet = self.connection.next_packet(2.0)
            self.assertIsNotNone(packet)
            self.assertEqual((packet.command, packet.kind), (TTY_OUT, EVENT))
            received += packet.body
        self.assertEqual(received, b'x' * 500)


if __name__ == '__main__':
    unittest.main()
