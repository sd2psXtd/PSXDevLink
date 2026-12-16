# DevLink protocol (version 1)

DevLink connects a host (PC/Mac) to a PS1 or PS2 through an sd2psx card in
DevLink Mode. The console talks to the card over SIO/SIO2 with the frames
below; the card bridges them to a USB CDC data port. Version 1 is
unreleased and may still change without a version bump.

Measured on a real PS1 (SCPH-7002 class, sd2psx `feature/v2`, 2026-12-08):
SIO0 calibrates to reload `0x12`, ping round trip 3.0 ms, host to console
62 KiB/s (PS-X EXE upload), console to host 49 KiB/s (TTY), no loss.

Reference implementations: C in `src/` + `include/devlink/` (frame, link,
app, usb), Python in `devlink/`. Byte vectors shared by both live in
[tests/golden.txt](../tests/golden.txt).

## SIO frames

Only the console starts an exchange (selects the card). Both sides prepare
their outgoing frame before the exchange starts, so anything learned from the
peer's frame takes effect in the next exchange.

| Offset | Bytes | Meaning |
| ---: | ---: | --- |
| 0 | 1 | Prefix: console `0x8D` (card selection), adapter `0xFF` (the byte clocked while the card sees the selection) |
| 1 | 2 | ASCII `DL` |
| 3 | 1 | Version `1` |
| 4 | 1 | Type: `IDLE=0`, `HELLO=1`, `DATA=2`, `ACK=3`, `RESET=4` |
| 5 | 4 | Session ID |
| 9 | 2 | Sequence number (`DATA`) |
| 11 | 2 | Acknowledgement: last in-order sequence stored (with `ACK_VALID`) |
| 13 | 2 | Payload length, 0–235 |
| 15 | 1 | Flags: bit 0 `ACK_VALID` |
| 16 | 1 | Window: further frames the sender can store after the acknowledged one |
| 17 | n | Payload |
| 17+n | 4 | CRC-32/ISO-HDLC over offsets 1 to 16+n |

A frame is `21 + n` bytes, at most 256. Integers are little endian. The CRC
uses the reflected polynomial `0xEDB88320`, all-ones initial value and final
XOR (check value for `123456789`: `0xCBF43926`); implementations use a
256-entry table. Unknown versions, types or flags, malformed control headers
and CRC errors are rejected; the prefix is checked by the transport.

**Exchange length.** On PS1 an exchange clocks `max(console frame, adapter
frame)` bytes. Both sides learn the other's length from bytes 13–14, i.e.
after 15 bytes (`dl_exchange_length`), and pad their own frame with zeros.
The card ACKs every byte but the last. On PS2 the console always clocks 256
bytes (SIO2 transfers are fixed). Bytes after a frame's CRC are ignored.

**Header rules.** `DATA` has a nonzero session and 1–235 payload bytes.
Control frames have sequence 0 and no payload, except `HELLO`, which carries
an optional u16 receive limit (largest payload the sender accepts; 0 or
absent = 235). Only the unbound adapter's `IDLE` uses session 0, with no
flags and window 0. `RESET` has no flags and window 0. `ACK` requires
`ACK_VALID`.

## Link

- **Session.** The console picks a fresh nonzero session ID and sends `HELLO`
  until the adapter answers with a `HELLO` of the same session (one exchange
  later). A `HELLO` with a new session resets the adapter's link state; a
  repeated `HELLO` of the current session is answered without clearing state
  until data has been accepted or acknowledged. After that, a same-session
  `HELLO` with a nonzero window indicates a restart and clears link state;
  a window-zero calibration probe preserves it. An adapter `IDLE` with
  session 0 ends the console's session. `RESET` from the adapter makes the
  console send `HELLO` again in the same session.
- **Sliding window (go-back-N).** Each side keeps up to `DL_LINK_SLOTS`
  unacknowledged frames (default 8; the sd2psx firmware uses 4) and sends the
  next one in every exchange while the peer's window allows. Receivers store
  only the next expected sequence, acknowledge cumulatively, and advertise in
  `window` how many more frames they can store. A frame still unacknowledged
  two completed exchanges after it was sent is resent together with
  everything after it. Sequences are u16 and wrap.
- **Streaming.** Because both frames are prepared before the exchange, an
  acknowledgement arrives one exchange after the data; with a window of 2 or
  more, a steady stream moves one full frame per exchange in each direction.
- **Lost exchanges.** A transport that aborts an exchange skips the
  completion step, so both link states stay as they were and the same frames
  go out again.
- **PS2.** On a retail PS2 in the dedicated mode, the console sends the
  standard `0x81 0x11` card probe on the same port right before every `0x8D`
  exchange. The firmware accepts the next selection only within 25 ms of the
  probe.

## PS1 transport

The PS1 SDK (`sdk/ps1/`, see [ps1-sdk.md](ps1-sdk.md)) runs one exchange per
poll in a tight register loop: write a byte, wait for RX, read it, wait for
the ACK interrupt latch and for ACK to be released, clear the latch. The
sd2psx answers with a fast ACK (2.4 µs, the PS1MMCE timing). The console
calibrates the fastest reliable reload after every link-up: an `IDLE` at the
standard rate, then four `HELLO`/`IDLE` pairs at the candidate rate (the
`HELLO` must not be answered by a `HELLO`, the following `IDLE` must be),
bisected between `0x88` and `0x02`. Probes carry window 0 and no
acknowledgement, so they leave the link state alone. A frame that fails at
the calibrated rate drops the console back to the standard rate.

## PS2 transport

`devlink.irx` (`sdk/ps2/`, see [ps2-sdk.md](ps2-sdk.md)) runs each exchange
under sio2man's lock with mcman's port settings: the `0x81 0x11` probe as a
4-byte PIO transfer (the card answers `0x2b 0x55` in bytes 2–3), then the
frame as a 256-byte DMA transfer in both directions. The IOP device sends
its frame zero-padded to 256 bytes and does not calibrate a rate.

## USB data port

The sd2psx in DevLink Mode has two CDC ports: the firmware console (first)
and the DevLink data port (second, interface "PSX DevLink", serial number
ending in `-DL`). The data port carries records: kind byte, u16 payload
length, payload, CRC-32 over kind to payload, COBS encoded, followed by a
zero delimiter. Receivers tolerate any read boundaries and skip bad records
through the next delimiter.

| Kind | Direction | Payload |
| ---: | --- | --- |
| 1 `DATA` | both | one application packet (12–235 bytes) |
| 2 `LINK` | adapter to host | u8 up (0/1), u32 console session, u16 console receive limit |

- The host opens the port with DTR low, flushes, then raises DTR. The adapter
  first sends a `LINK` record with the current state, then the backlog, then
  live records. A `LINK` record follows every change of link state or
  session, in order with the data around it.
- The console link runs without a host. Only `TTY_OUT` events enter the
  offline backlog. The adapter keeps up to 32768 packets in PSRAM or 32 in
  RAM and drops the oldest when full. Bytes in USB buffers may be lost at
  disconnect. Requests and responses are never replayed from this backlog.
- After two seconds without a valid console exchange the adapter reports
  `LINK` down. Polling can resume with the same session ID. Every down/up
  transition or change of active session creates a new host generation.
  Unresolved requests fail and an upload cannot continue across generations.
  A response received before the transition remains valid.
- The adapter discards unsent commands when the port closes or the link
  stalls. An unacknowledged transmission forces a new handshake to avoid
  retransmitting an old command. Its outcome is uncertain. Check console
  state before retrying a state-changing operation.
- The Python client randomizes the first request ID and verifies a fresh
  `PING` echo before `UPLOAD_BEGIN`, `UPLOAD_ABORT`, `EXECUTE` and `RESET`.
  It keeps the probe and command on the same link generation.

## Application packets

One link payload is one packet: a 12-byte header (u16 command, u8 kind,
u8 status, u32 request ID, u32 run ID) and 0–223 body bytes. Kinds: request
0, response 1, event 2. A request gets exactly one response with the same
command, request ID and run ID; an event gets none. Status: `OK=0`,
`NOT_SUPPORTED=1`, `INVALID=2`, `BUSY=3`, `WRONG_STATE=4`, `CHECKSUM=5`.
Packets are handled in order. C API: `include/devlink/app.h`.

| ID | Command | Kind | Body |
| ---: | --- | --- | --- |
| `0x0001` | `GET_INFO` | request | empty; response: UTF-8 identification |
| `0x0002` | `PING` | request | any; echoed |
| `0x0003` | `GET_STATUS` | request | empty; response: u8 state (idle 0, receiving 1, ready 2), u8 target, u32 size, u32 received |
| `0x0100` | `UPLOAD_BEGIN` | request | u8 target, u32 file size, u32 CRC-32 of the file |
| `0x0101` | `UPLOAD_DATA` | event | u32 file offset, 1–219 file bytes, in order. A rejected chunk fails the run at `UPLOAD_END`. (Also accepted as a request; the response is the next offset.) |
| `0x0102` | `UPLOAD_END` | request | empty; `OK` once length and CRC match |
| `0x0103` | `UPLOAD_ABORT` | request | empty |
| `0x0104` | `EXECUTE` | request | NUL-terminated UTF-8 arguments, up to 223 bytes; PS-X EXE and EE ELF return a receipt before launch and wait for its link acknowledgement. IOP IRX loads first and returns the module ID and result (two little-endian 32-bit values). |
| `0x0105` | `RESET` | request | empty; stops the running program and restarts the console loader after link acknowledgement of the response (PS2 loader; the PS1 loader answers `NOT_SUPPORTED`) |
| `0x0200` | `TTY_OUT` | event | console output bytes (console to host) |
| `0x0201` | `TTY_IN` | event | input bytes (host to console) |

Targets: PS-X EXE 1, EE ELF 2, IOP IRX 3. Reserved ranges: `0x0106`, further TTY/event commands `0x0202`–`0x02FF`,
memory/register/debug `0x0300`–`0x03FF`, files `0x0400`–`0x04FF`, tests
`0x0500`–`0x05FF`. `0x8000`–`0xFFFF` are defined by the running program
(`DL_CMD_APP_FIRST`). Unknown requests get `NOT_SUPPORTED`.

## USB Gecko comparison

The USB Gecko (GameCube/Wii) is a raw byte pipe through an FTDI FIFO; there
is no separate data or serial mode: loaders and `printf` output share the
one stream, and the protocol on top is up to the software. DevLink keeps one
data port too (the firmware console is the card's own command port, like
FlipperMCE's first CDC port) and carries both upload/run traffic and TTY on
it as application packets, with framing, CRC and retransmission that the
Gecko leaves to the program. Output is buffered while no host is attached.
