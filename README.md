# PSX DevLink

A development link for sending homebrew from a computer to a PlayStation or
PlayStation 2 through a compatible memory-card adapter. The console polls the
adapter over SIO or SIO2. The adapter passes the same application packets to the
PC through a dedicated USB CDC connection.

[Download DevLink releases](https://github.com/sd2psXtd/PSXDevLink/releases) · [Choose an image and set up the host](RELEASE.md)

| Component | Available |
| --- | --- |
| Protocol | [v1](docs/protocol.md): variable-length frames, go-back-N link window, application packets with TTY. Portable C and Python codecs, simulator, golden vectors, C/Python interop test. |
| Firmware | sd2psx `develop` has a **DevLink** USB mode (PS1 or PS2 transport) with fast ACK, a second CDC data port and a PSRAM backlog. See the [firmware notes](docs/firmware.md). |
| PS1 SDK | [`dl_device` device](docs/ps1-sdk.md) for any PS1 program: link, rate calibration, TTY in/out, request handler, events. |
| PS1 | [PS1 loader](sdk/ps1/loader/) with standalone PS-X EXE and mid-boot cartridge ROM, on-screen log and BOOT.EXE/BIOS fallback. |
| PS2 SDK | [`devlink.irx`](docs/ps2-sdk.md) IOP module (SIO2 through sio2man, `tty` driver, SIF RPC), `libdevlink` EE client, `devlink-loader.elf` (ps2link counterpart: EE ELF and IRX upload, run, reset) and a TTY example. Tested on a retail PS2: link, ELF run, TTY, repeated run/reset. |
| Host | CLI (`info`, `status`, `wait`, `ping`, `upload`, `run --tty`, `reset`, `tty`, `send`, `--json`, port discovery), local socket daemon with TTY buffer, optional stdio MCP server. |

## Project layout

| Path | Contents |
| --- | --- |
| `devlink/`, `include/`, `src/`, `tests/` | Host CLI, daemon and MCP server, shared protocol and native tests. |
| `sdk/ps1/` | PS1 console SDK ([guide](docs/ps1-sdk.md)). Includes the [loader](sdk/ps1/loader/). |
| `sdk/ps2/` | PS2 SDK: `iop/` (`devlink.irx`), `ee/` (`libdevlink`), `loader/`, `examples/ttytest/`, Docker build ([guide](docs/ps2-sdk.md)). |
| `platform/ps2/` | EE ELF preflight shared by the PS2 loader and the native tests. |
| `build/` | Local build output (not tracked). |
| `docs/` | [Current status and all work packages](docs/work-packages.md), the [original plan](docs/original-plan.md), protocol and platform research. |

The firmware side lives in the sd2psXtd firmware repository (branch
`feature/v2`, see the [firmware notes](docs/firmware.md)).

## Build and run the simulator

Use a C99 compiler, CMake 3.16+, and Python 3.8+. The base test suites use the
standard library. Run from this directory.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
python3 -m devlink.cli --sim info
python3 -m devlink.cli --sim ping hello
python3 -m devlink.cli --sim run path/to/homebrew.exe --target ps1 --arg smoke
```

With `--sim`, the simulator treats the uploaded image as opaque bytes and
records the simulated execution state. Target names `ps1`, `ee`, and `iop`
exercise the same workflow; without `--target`, `.exe`/`.psx` mean `ps1`,
`.elf` means `ee` and `.irx` means `iop`. `reset` stops the running program
and restarts the console loader (PS2 loader).

## Use the dedicated CDC link

Enter `set mode devlink ps1` (or `ps2`) on the adapter's USB serial console;
the mode stays set until `set mode ps1|ps2`. The adapter then shows a second
serial port for DevLink data (`usbmodem…4` on macOS; the console stays on
`usbmodem…1`). The CLI finds the data port; `--port` overrides it.

```sh
python3 -m pip install 'pyserial==3.5'
python3 -m devlink.cli info
python3 -m devlink.cli run path/to/homebrew.exe --tty      # upload, execute, show output
python3 -m devlink.cli tty                                 # console output; typed lines go to the console
python3 -m devlink.cli send "stats"
```

`upload` verifies an image and leaves execution to a separate operation.
Console output that arrives while no host is attached is kept by the adapter
(up to 8 MB in PSRAM) and shown on the next connection. A reset or
disconnect invalidates an upload; the CLI reports a failed request rather
than retrying commands automatically. On the rig an upload runs at about
60 KiB/s and a ping takes 3 ms.

## Local daemon and MCP

Use a fresh user-owned socket directory with mode `0700`. Run the daemon
from this project directory in its own process. Replace `--simulate` with
`--port PORT` to route requests to an actual serial connection.

```sh
socket_dir=$(mktemp -d)
python3 -m devlink.daemon --socket "$socket_dir/devlink.sock" --simulate
```

For an MCP client, configure its subprocess to run
`python3 -m devlink.mcp_server --socket /path/to/devlink.sock` with this
directory as its working directory. Install the tested official SDK with
`python3 -m pip install 'mcp==1.29.0'` in that Python environment. The
daemon keeps one connection, serializes operations and keeps the last 1 MiB
of console output (`tty_read` with a cursor, `tty_write`, `run`). Coordinate
run IDs and offsets among clients using its one upload slot. Binary fields
are base64 and each upload chunk carries 1–219 decoded bytes. [pySerial 3.5 (BSD)](https://pypi.org/project/pyserial/3.5/), [MCP Python SDK 1.29.0 (MIT)](https://pypi.org/project/mcp/1.29.0/).

## Console targets and hardware qualification

Build the PS1 images using the [loader instructions](sdk/ps1/loader/README.md).
Build the PS2 SDK with `docker build -t psxdevlink-ps2 sdk/ps2` and
`docker run --rm -v "$PWD":/work -w /work/sdk/ps2 psxdevlink-ps2 make`
([PS2 SDK](docs/ps2-sdk.md)). The RP2040 firmware builds independently. Console bus timing and
retail cartridge boot require hardware qualification. [Console source pins and constraints](docs/consoles.md).

## Building and publishing a release

From a clean checkout with Docker, Python 3, CMake and a native C compiler,
check out the MMCE dependency as described in the [PS1 build guide](sdk/ps1/loader/README.md).
Run `bash tools/build_release.sh` to test and package all targets in `dist/`.
The script rebuilds the PS2 SDK outputs. Set `PS1_MMCE_ROOT` to reuse a
checkout of the pinned SDK.

Pushes and pull requests run the DevLink workflow with read-only permissions.
To release, update the project version in `CMakeLists.txt` and the notes in
`RELEASE.md`. Run **Actions → DevLink → Run workflow** on `main` with
**publish** enabled. After verification the release job commits only the
checksum manifest under `releases/vX.Y.Z/`, tags that commit and publishes
the build artifacts as a GitHub prerelease. It never force-updates a tag.
