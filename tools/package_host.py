"""Build a reproducible ZIP of the Python host tools."""

import argparse
from pathlib import Path
from stat import S_IFREG
from tempfile import NamedTemporaryFile
from zipfile import ZipFile, ZipInfo


ROOT = Path(__file__).resolve().parents[1]
BUNDLE = 'devlink-python'
LAUNCHERS = {
    'devlink_cli.py': 'cli',
    'devlink_daemon.py': 'daemon',
    'devlink_mcp.py': 'mcp_server',
}
README = """# PSX DevLink Python host tools

Extract the ZIP and open the `devlink-python` directory. Python 3.8 or
newer runs the CLI and simulator. The daemon uses Unix domain sockets.

## Try the simulator

```sh
python3 devlink_cli.py --sim info
python3 devlink_cli.py --sim ping hello
python3 devlink_cli.py --sim run path/to/homebrew.exe --target ps1
```

The simulator uses only the Python standard library. Run any launcher
with `--help` to see its options.

## Connect to a console

Install pySerial in your Python environment, enable `set mode devlink ps1`
or `set mode devlink ps2` on the adapter's USB serial console, then use
the DevLink data port. `--port PORT` overrides CLI port discovery.

```sh
python3 -m pip install -r requirements-serial.txt
python3 devlink_cli.py info
python3 devlink_cli.py run path/to/homebrew.exe --tty
```

## Run the daemon and MCP server

Start the daemon in its own terminal using a private socket directory.
Use `--port PORT` in place of `--simulate` to connect it to hardware.

```sh
socket_dir=$(mktemp -d)
printf '%s\\n' "$socket_dir/devlink.sock"
python3 devlink_daemon.py --socket "$socket_dir/devlink.sock" --simulate
```

The optional MCP server requires Python 3.10 or newer. Install the SDK
with `python3 -m pip install -r requirements-mcp.txt`. Configure your MCP
client to launch the interpreter from that environment with the absolute
path to `devlink_mcp.py`, followed by `--socket` and the absolute socket
path printed above. The server communicates with the client over stdio.
"""


def build_archive(output):
    entries = {
        path.relative_to(ROOT).as_posix(): path.read_bytes()
        for path in (ROOT / 'devlink').rglob('*.py')
    }
    entries.update({
        filename: (f'from devlink.{module} import main\n\n\n'
                   "if __name__ == '__main__':\n    raise SystemExit(main())\n").encode()
        for filename, module in LAUNCHERS.items()
    })
    entries.update({
        'README.md': README.encode(),
        'requirements-serial.txt': b'pyserial==3.5\n',
        'requirements-mcp.txt': b'mcp==1.29.0\n',
    })

    output.parent.mkdir(parents=True, exist_ok=True)
    with NamedTemporaryFile(dir=output.parent, delete=False) as temporary:
        temp_path = Path(temporary.name)
    try:
        # Fixed timestamps, modes and ordering with stored entries keep the
        # archive independent of source metadata and zlib versions.
        with ZipFile(temp_path, 'w') as archive:
            for name, contents in sorted(entries.items()):
                entry = ZipInfo(f'{BUNDLE}/{name}')
                entry.create_system = 3  # Unix file mode encoding
                entry.external_attr = (S_IFREG | 0o644) << 16
                archive.writestr(entry, contents)
        temp_path.replace(output)
    finally:
        temp_path.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path, help='destination ZIP path')
    args = parser.parse_args()
    build_archive(args.output)
    print(args.output)


if __name__ == '__main__':
    main()
