# PSX DevLink work packages

[Original specification and implementation plan](original-plan.md) preserves the
planning document supplied by the user, including its scope, acceptance criteria,
and staged release strategy. This page tracks implementation as of 2026-12-08.

## Goal and sequencing

Give an agent a common host interface for building, deploying, executing and
checking homebrew on PS1 and PS2. The RP2040 bridges USB to a console-initiated
SIO/SIO2 exchange. WP0 informs WP1. Once the protocol contract is available, WP2
through WP5 can proceed independently against the simulator. WP6 integrates the
pieces on physical consoles. WP7 adds application libraries and the automation
workflow. WP8 adds advanced debugging and recovery.

## Plan and current status

| WP | Original deliverable and acceptance | Current status |
| --- | --- | --- |
| **WP0 — Research and protocol definition** | Survey identifiers, SIO timing and SIO2 limits, electrical safety, USB endpoints, PS2Link and cartridge formats. Record the allocation and design decisions. | Documented in [firmware research](firmware.md) and [console research](consoles.md), with upstream pins and licensing. `0x8D` and the physical exchange remain provisional pending hardware qualification. |
| **WP1 — Shared protocol implementation** | Portable C framing, CRC, retransmission, flow control, session management, Python interoperability and golden vectors. Pass native tests and simulated full-duplex communication. | Protocol v1 ([spec](protocol.md)): variable-length frames (21–256 bytes), go-back-N window (8 slots, 4 on the adapter), application packets with TTY events. C/Python codecs, link, simulator, vectors and cross-language tests pass. |
| **WP2 — sd2psXtd firmware** | Shared SIO handler, dispatcher integration, inter-core queues, USB interface and opt-in setting. Exercise simulated transfers, build supported boards and preserve normal card operation. | sd2psx `feature/v2`: DevLink boot mode with serial console plus DevLink data CDC, fast ACK (as PS1MMCE), bridge buffers borrowed from the card buffer (RAM 84 %), PSRAM slot backlog for output while no host is attached. Native bridge/CDC tests pass and the image runs on the rig. Physical regression of the normal card modes and the PS2 electrical guard is still due. |
| **WP3 — PS1 launcher** | SIO0, PS-X EXE streaming and validation, startup display, layout and cartridge packaging. Build the EXE and ROM and run an uploaded executable. | [PS1 SDK](ps1-sdk.md) (`dl_device` device) plus the loader built on it: PS-X EXE (standard and low 0x801C0000) and mid-boot cartridge ROM, TTY test program. Eight PCSX-Redux scenarios pass with a modelled adapter. On hardware the v6 cartridge boots, uploads (58 KiB/s) and executes. |
| **WP4 — PS2 launcher** | IOP SIO2 driver, SIF RPC and PS2Link adaptation for EE ELF and IOP IRX execution. Upload and launch both test targets. | Working on a retail PS2 (link, ELF run, TTY, run/reset): `devlink.irx` (SIO2 through sio2man's transfer API, `tty` driver, SIF RPC with deferred requests), `libdevlink` (EE), `devlink-loader.elf` (EE ELF/IRX upload, execute, reset; ps2link model) and `devlink-ttytest.elf`. Open: IRX upload on hardware, `host:` files, exception reporting. See [ps2-sdk.md](ps2-sdk.md). |
| **WP5 — Host CLI** | Python discovery, upload, execution, monitoring, status, benchmarks and JSON output. Pass simulated end-to-end tests. | CLI with port discovery, `info`, `status`, `wait`, `ping`, `upload`, `run --tty` (target from the file suffix), `reset`, `tty`, `send` and `--json`. Benchmarks are scratch scripts on the rig, not CLI commands yet. |
| **WP6 — Hardware validation** | Verify timing, packet size, electrical safeguards, integrity, resets, throughput and regressions. Repeat executable uploads on real PS1 and PS2. | PS1 on the rig (2026-12-08): upload 62 KiB/s with the EXE loader (was 8.6), 58 KiB/s from the v6 cartridge; ping 3.0 ms (was 6.2); console TTY 48.7 KiB/s without loss; 1 MiB backlog delivered in 2–6 s. Open: mass-storage writes reset the adapter on `feature/v2`, about two backlog packets are lost when the host closes the port mid-stream, logic captures, the PS2 path. |
| **WP7 — Agent integration** | Application SDKs, structured tests, daemon, MCP server and example workflows. Demonstrate automated build, deployment, execution and evaluation on hardware. | Daemon (TTY buffer, `run`) and stdio MCP server pass simulator tests. The PS1 SDK is in place and the EE/IOP SDK runs on a retail PS2; a complete automated hardware run remains open. |
| **WP8 — Advanced debugging** | Resident monitor, exception and memory/register inspection, GDB evaluation and optional hardware reset. Demonstrate remote debugging and recovery with supported apps. | Planned. Current work prioritizes standalone deployment. |

## Decisions made during implementation

- The original plan proposed an opt-in extension to normal memory-card mode and
  a second CDC interface. The requested implementation uses a separate
  **DevLink** boot mode alongside PS1 and PS2, with its own single binary CDC
  profile. Normal card, MMCE, MCA and MSC operation use their existing modes.
  Revised 2026-12-06 (sd2psx `feature/v2`): the mode keeps the serial console
  and adds the DevLink data port as a second CDC (FlipperMCE USB Gecko
  style), and it is entered over USB serial only (`set mode devlink`).
- The original firmware baseline was `feat/GUI_v2` at
  `9b36a3f76f1080f33d7bb6fa936ef25d8367c453`. The current images use
  `feat/mmce_fs` at `ecb88300dcda9b1e1d92c0dbb0f376c9d5a648f6`.
- The PS2 path retains the standard `0x81 0x11` probe before each DevLink
  exchange and requires qualification of the electrical behavior and 128-byte
  transfer on real SIO2. The dedicated USB and SIO tasks use bounded buffering,
  and transfers do not depend on SD or PSRAM.
- The PS1 standalone executable loader and ROM are freestanding. The resident
  monitor and application SDK remain later deliverables. Keep simulated,
  cross-build and hardware results distinct when updating this plan.
