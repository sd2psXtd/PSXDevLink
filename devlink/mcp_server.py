"""Optional stdio MCP adapter for a separately running local DevLink daemon.

Install the official Python SDK's compatible v1 API: pip install 'mcp==1.29.0'
Launch: python -m devlink.mcp_server --socket /private/path/devlink.sock
The SDK is imported only at startup. No serial port is opened by this process.
Binary data/results use base64; upload chunks contain 1-219 decoded bytes.
devlink_run uploads a local file and executes it; the console's TTY output is
read with devlink_tty_read and a cursor. Upload calls share the daemon's single
global launcher upload. No build, shell, debugging or network MCP transport.
"""

from __future__ import annotations

import argparse
from .daemon import call


def create_server(path, *, timeout=10.0, factory=None, invoke=call):
    if factory is None:
        try:
            from mcp.server.fastmcp import FastMCP
        except ImportError as error:
            raise RuntimeError("install optional official SDK: pip install 'mcp==1.29.0'") from error
        factory = FastMCP
    server = factory('PSX DevLink')

    @server.tool()
    def devlink_status() -> dict[str, str | bool]:
        """Read launcher state and upload progress (base64 application response)."""
        return invoke(path, 'status', timeout=timeout)

    @server.tool()
    def devlink_info() -> dict[str, str | bool]:
        """Read launcher implementation information."""
        return invoke(path, 'info', timeout=timeout)

    @server.tool()
    def devlink_link() -> dict:
        """Whether a console is linked, and its session (changes on console reset)."""
        return invoke(path, 'link', timeout=timeout)

    @server.tool()
    def devlink_run(file: str, target: str = 'ps1', arguments: list[str] | None = None) -> dict:
        """Upload a local executable (ps1 EXE, ee ELF, iop IRX) and execute it."""
        return invoke(path, 'run', timeout=max(timeout, 600.0), path=file, target=target,
                      arguments=arguments or [])

    @server.tool()
    def devlink_tty_read(cursor: int = 0) -> dict:
        """Console text output from `cursor` (base64, up to 2 KiB) and the next cursor."""
        return invoke(path, 'tty_read', timeout=timeout, cursor=cursor)

    @server.tool()
    def devlink_tty_write(data: str) -> dict:
        """Send base64 input to the console program's TTY."""
        return invoke(path, 'tty_write', timeout=timeout, data=data)

    @server.tool()
    def devlink_ping(data: str) -> dict[str, str | bool]:
        """Echo up to 223 bytes, supplied as base64."""
        return invoke(path, 'ping', timeout=timeout, data=data)

    @server.tool()
    def devlink_upload_begin(target: int, size: int, crc32: int, run_id: int) -> dict[str, str | bool]:
        """Begin a user-owned homebrew image upload; does not execute it."""
        return invoke(path, 'upload_begin', timeout=timeout, target=target, size=size, crc32=crc32, run_id=run_id)

    @server.tool()
    def devlink_upload_data(offset: int, data: str, run_id: int) -> dict[str, str | bool]:
        """Upload 1-219 base64-encoded bytes at the next contiguous offset (no reply)."""
        return invoke(path, 'upload_data', timeout=timeout, offset=offset, data=data, run_id=run_id)

    @server.tool()
    def devlink_upload_end(run_id: int) -> dict[str, str | bool]:
        """Validate complete upload length and CRC; does not execute it."""
        return invoke(path, 'upload_end', timeout=timeout, run_id=run_id)

    @server.tool()
    def devlink_upload_abort(run_id: int) -> dict[str, str | bool]:
        """Discard the identified upload."""
        return invoke(path, 'upload_abort', timeout=timeout, run_id=run_id)

    @server.tool()
    def devlink_execute(run_id: int, arguments: list[str]) -> dict[str, str | bool]:
        """Explicitly execute an uploaded homebrew image with bounded arguments."""
        return invoke(path, 'execute', timeout=timeout, run_id=run_id, arguments=arguments)

    return server


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--socket', required=True)
    parser.add_argument('--timeout', type=float, default=10.0)
    args = parser.parse_args(argv)
    create_server(args.socket, timeout=args.timeout).run(transport='stdio')


if __name__ == '__main__':
    main()
