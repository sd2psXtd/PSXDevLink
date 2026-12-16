import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
import unittest
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[1]


class HostPackageTests(unittest.TestCase):
    def setUp(self):
        temporary = TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.archive = self.directory / 'dist' / 'devlink-python.zip'
        self.build_archive(self.archive)
        self.bundle = self.directory / 'devlink-python'

    def run_python(self, *args, cwd=None, check=True):
        return subprocess.run([sys.executable, '-E', '-B', *args], cwd=cwd or self.directory,
                              capture_output=True, text=True, timeout=6, check=check)

    def build_archive(self, path):
        self.run_python(str(ROOT / 'tools' / 'package_host.py'), str(path))

    def unpack(self):
        with ZipFile(self.archive) as archive:
            archive.extractall(self.directory)

    def test_archive_is_reproducible_and_includes_all_host_modules(self):
        another_archive = self.directory / 'second.zip'
        self.build_archive(another_archive)
        self.assertEqual(self.archive.read_bytes(), another_archive.read_bytes())
        modules = {path.relative_to(ROOT).as_posix(): path.read_bytes()
                   for path in (ROOT / 'devlink').rglob('*.py')}
        with ZipFile(self.archive) as archive:
            expected = modules.keys() | {
                'README.md', 'requirements-serial.txt', 'requirements-mcp.txt',
                'devlink_cli.py', 'devlink_daemon.py', 'devlink_mcp.py',
            }
            self.assertCountEqual(archive.namelist(), [f'devlink-python/{name}' for name in expected])
            for name, contents in modules.items():
                self.assertEqual(archive.read(f'devlink-python/{name}'), contents, name)

    def test_unpacked_launchers(self):
        self.unpack()
        for launcher in ('devlink_cli.py', 'devlink_daemon.py', 'devlink_mcp.py'):
            result = self.run_python(str(self.bundle / launcher), '--help')
            self.assertIn('usage:', result.stdout)

        cli = str(self.bundle / 'devlink_cli.py')
        reply = self.run_python(cli, '--sim', '--json', 'ping', 'from bundle')
        self.assertEqual(json.loads(reply.stdout)['ping'], 'from bundle')
        failure = self.run_python(cli, '--sim', '--json', 'run', 'missing.exe', check=False)
        self.assertEqual(failure.returncode, 1)
        self.assertIn('error', json.loads(failure.stdout))

    def test_unpacked_daemon_answers_simulator_request(self):
        self.unpack()
        socket_path = self.directory / 'sock'
        command = [sys.executable, '-E', '-B', str(self.bundle / 'devlink_daemon.py'),
                   '--socket', str(socket_path), '--simulate']
        with subprocess.Popen(command, cwd=self.directory, stderr=subprocess.PIPE, text=True) as daemon:
            try:
                deadline = time.monotonic() + 4
                while not socket_path.exists() and daemon.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.01)
                if not socket_path.exists():
                    daemon.terminate()
                    _, errors = daemon.communicate(timeout=2)
                    self.fail(f'simulator daemon did not start: {errors}')

                client = ('import json, sys; from devlink.daemon import call; '
                          "print(json.dumps(call(sys.argv[1], 'ping', data='eA==')))")
                reply = self.run_python('-c', client, str(socket_path), cwd=self.bundle)
                self.assertEqual(json.loads(reply.stdout), {'data': 'eA==', 'simulated': True})
            finally:
                if daemon.poll() is None:
                    daemon.terminate()
                    try:
                        daemon.communicate(timeout=2)
                    except subprocess.TimeoutExpired:
                        daemon.kill()
                        daemon.communicate()
        self.assertEqual(daemon.returncode, 0)
        self.assertFalse(socket_path.exists())
