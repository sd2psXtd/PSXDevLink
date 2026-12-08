import base64
import os
from pathlib import Path
import socket
import struct
import tempfile
import threading
import time
import unittest
import zlib

from devlink.app import SimulatedLauncher
from devlink.simulator import simulated_connection
from devlink.daemon import Daemon, call, _receive, MAX_FRAME
from devlink.mcp_server import create_server


class DaemonTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.path = Path(self.temp.name) / 'devlink.sock'
        self.daemon = Daemon(self.path, simulated_connection(SimulatedLauncher(), timeout=.3), timeout=.3)
        self.daemon.start()
        self.thread = threading.Thread(target=self.daemon.serve_forever)
        self.thread.start()

    def tearDown(self):
        self.daemon.close()
        self.thread.join(2)
        self.assertFalse(self.thread.is_alive())
        self.assertFalse(self.path.exists())
        self.temp.cleanup()

    def test_permissions_simulation_upload_execute_and_parallel_clients(self):
        self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)
        image = b'homebrew'
        call(self.path, 'upload_begin', target=1, size=len(image), crc32=zlib.crc32(image), run_id=7)
        call(self.path, 'upload_data', offset=0, data=base64.b64encode(image).decode(), run_id=7)
        call(self.path, 'upload_end', run_id=7)
        result = call(self.path, 'execute', run_id=7, arguments=['test'])
        call(self.path, 'tty_write', data=base64.b64encode(b'echo me').decode())
        data, cursor = b'', 0
        for _ in range(50):
            reply = call(self.path, 'tty_read', cursor=cursor)
            data += base64.b64decode(reply['data'])
            cursor = reply['cursor']
            if data == b'echo me':
                break
            time.sleep(.02)
        self.assertEqual(data, b'echo me')
        self.assertTrue(call(self.path, 'link')['up'])
        self.assertTrue(result['simulated'])
        self.assertIn(b'SIMULATED', base64.b64decode(result['data']))
        results = []
        def ping():
            results.append(call(self.path, 'ping', data='eA=='))
        threads = [threading.Thread(target=ping) for _ in range(8)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join(2)
        self.assertEqual(len(results), 8)
        self.assertTrue(all(result['data'] == 'eA==' for result in results))

    def test_invalid_operation_bounds_and_recovery(self):
        for message in ({'op': 'shell'}, {'op': 'info', 'extra': 1},
                        {'op': 'ping', 'data': '***'},
                        {'op': 'upload_data', 'offset': 0, 'data': 'eA==' * 200, 'run_id': 1},
                        {'op': 'upload_begin', 'target': 1, 'size': 1 << 25, 'crc32': 0, 'run_id': 1},
                        {'op': 'execute', 'run_id': True, 'arguments': []}):
            with self.assertRaises(ValueError):
                self.daemon.dispatch(message)
        self.assertTrue(call(self.path, 'info')['simulated'])

    def test_overlong_and_truncated_frames_deadline_then_recovery(self):
        with socket.socket(socket.AF_UNIX) as sock:
            sock.connect(str(self.path))
            sock.sendall(struct.pack('!I', MAX_FRAME + 1))
            result = _receive(sock, time.monotonic() + 1)
            self.assertFalse(result['ok'])
        with socket.socket(socket.AF_UNIX) as sock:
            sock.connect(str(self.path))
            sock.sendall(b'\0')
            time.sleep(.4)
        self.assertTrue(call(self.path, 'info')['simulated'])

    def test_no_replace_existing_socket(self):
        second = Daemon(self.path, simulated_connection(SimulatedLauncher()))
        with self.assertRaises(OSError):
            second.start()
        self.assertTrue(call(self.path, 'info')['simulated'])

    def test_fragmented_frame(self):
        import json
        raw = json.dumps({'op': 'info'}).encode()
        with socket.socket(socket.AF_UNIX) as sock:
            sock.connect(str(self.path))
            for byte in struct.pack('!I', len(raw)) + raw:
                sock.sendall(bytes([byte]))
            self.assertTrue(_receive(sock, time.monotonic() + 1)['ok'])

    def test_reject_insecure_directory(self):
        directory = Path(self.temp.name) / 'insecure'
        directory.mkdir(mode=0o755)
        with self.assertRaises(ValueError):
            Daemon(directory / 'sock', simulated_connection(SimulatedLauncher())).start()


class MCPTests(unittest.TestCase):
    def test_thin_tools_without_optional_sdk(self):
        class Server:
            def __init__(self, name):
                self.tools = {}
            def tool(self):
                def register(function):
                    self.tools[function.__name__] = function
                    return function
                return register
        calls = []
        def invoke(*args, **kwargs):
            calls.append((args, kwargs))
            return {'data': '', 'simulated': True}
        server = create_server('/private/socket', factory=Server, invoke=invoke)
        self.assertEqual(len(server.tools), 12)
        server.tools['devlink_upload_data'](0, 'eA==', 1)
        self.assertEqual(calls, [(('/private/socket', 'upload_data'),
                                {'timeout': 10.0, 'offset': 0, 'data': 'eA==', 'run_id': 1})])
