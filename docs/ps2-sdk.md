# PS2 DevLink SDK

On the PS2, DevLink runs on the IOP: `devlink.irx` owns the SIO2 exchanges
with the adapter and keeps the link alive whatever the EE does. EE programs
talk to it through SIF RPC with `libdevlink`. The PS2 DevLink loader is the
DevLink counterpart of ps2link.

**Status:** built with the ps2dev toolchain (GCC 15.2, current ps2sdk).
Tested on a retail PS2 (2026-12-08) with the sd2psx on memory card slot 2:
link, EE ELF upload and run, TTY in both directions (`flood 64`, long input
lines), and repeated `run`/`reset` cycles. IRX upload is not hardware-tested
yet.

| Path | Contents |
| --- | --- |
| `sdk/ps2/iop/` | `devlink.irx`: DevLink device (`src/device.c`) over SIO2, `tty` driver, RPC servers. |
| `sdk/ps2/ee/` | `libdevlink.a`: EE client (`sdk/ps2/include/devlink/ee.h`). |
| `sdk/ps2/include/devlink/ps2.h` | RPC contract between both sides. |
| `sdk/ps2/loader/` | `devlink-loader.elf`: the PS2 loader (ps2link counterpart). |
| `sdk/ps2/examples/ttytest/` | `devlink-ttytest.elf`: TTY example (tick, echo, `flood [KIB]`, `stats`). |
| `platform/ps2/elf_preflight.c` | EE ELF checks used by the loader (host-tested). |

## Build

```sh
docker build -t psxdevlink-ps2 sdk/ps2       # ps2dev/ps2dev plus make
docker run --rm -v "$PWD":/work -w /work/sdk/ps2 psxdevlink-ps2 make
```

The outputs are `iop/irx/devlink.irx`, `ee/lib/libdevlink.a`,
`loader/devlink-loader.elf` and `examples/ttytest/devlink-ttytest.elf`. All
sources compile with `-Wextra -Werror`.

## devlink.irx

- **Transport.** Each exchange takes sio2man's lock (`sio2_mc_transfer_init`
  / `sio2_transfer_reset`, as mcman does), sends the standard `0x81 0x11`
  probe on the card port (PIO, 4 bytes; the adapter answers `0x2b 0x55`),
  then the 256-byte DevLink frame in both directions by DMA, and releases
  the lock. Pads and memory cards keep working around it. Needs a sio2man
  with `sio2_transfer_reset`: `rom0:XSIO2MAN` or ps2sdk's `sio2man.irx`.
  Port settings are mcman's (`0xff020405`, `0x0005ffff`).
- **Device.** The shared `dl_device` (as on the PS1), without rate
  calibration. A poll thread runs exchanges back to back while data moves,
  every 4 ms when idle and every 20 ms while no adapter answers.
- **tty.** Like udptty, the module replaces the IOP `tty` device: IOP
  `printf` and EE `stdout` go to the host as DevLink TTY, EE `stdin` reads
  host input. Argument `notty` keeps the existing driver.
- **Host packets.** `PING`, `GET_INFO` and `TTY_IN` are answered on the IOP.
  Other requests and events go to the attached EE client, which fetches them
  with a blocking RPC and answers requests with `dl_ee_respond`. Until then
  no further host packet is taken. The module stops polling while its queue
  for the EE could not take a full window, so the adapter holds host data
  instead of anything being dropped. Without an attached client, requests get
  `NOT_SUPPORTED`.
- **Arguments:** `slot=0` / `slot=1` (first slot searched, default slot 2),
  `notty`.
- **Size:** 16.7 KB file, about 32 KB of IOP RAM.

## libdevlink (EE)

```c
#include "devlink/ee.h"

SifInitRpc(0);
if (!dl_ee_present()) {               /* not started by the DevLink loader */
    SifExecModuleBuffer(sio2man_irx, size_sio2man_irx, 0, NULL, &result);
    dl_ee_load_irx(devlink_irx, size_devlink_irx, NULL);
}
dl_ee_init();
printf("hello\n");                    /* to the host through the tty driver */
n = dl_ee_tty_read(buffer, sizeof(buffer));   /* host input, non-blocking */
```

| Call | Use |
| --- | --- |
| `dl_ee_set_mailbox(mailbox)` | Loader use: the module answers the host's `RESET` itself and signals it by SIF DMA (below). |
| `dl_ee_tty_write`, `dl_ee_tty_read` | TTY without going through stdio. |
| `dl_ee_send_event(command, run_id, body, n)` | Push your own data (commands from `DL_CMD_APP_FIRST`). |
| `dl_ee_attach(identity)` / `dl_ee_detach()` | Become the receiver of host requests and set the `GET_INFO` text. |
| `dl_ee_receive(&batch, timeout_ms)`, `dl_ee_next(&batch, &packet)` | Fetch host packets; blocks only the calling thread. |
| `dl_ee_respond(status, body, n)` | Answer the current request. |
| `dl_ee_status(&status)` | Link state, session, slot, polls, dropped TTY bytes, queue. |

Only one client is attached at a time. Under the loader, the loader is
attached, so programs it starts use TTY and events and leave requests to the
loader.

## Loader (ps2link counterpart)

`devlink-loader.elf` resets the IOP, loads `sio2man.irx` and `devlink.irx`
from its own image, attaches as `PS2 DevLink loader (EE …)`, and waits for
the host on memory card slot 2.

```sh
python3 -m devlink.cli run program.elf --arg foo --tty   # EE ELF (target from the suffix)
python3 -m devlink.cli run module.irx                     # IOP module
python3 -m devlink.cli reset                              # stop the program, restart the loader
```

| ps2link | DevLink loader |
| --- | --- |
| Loaded high (`LOADHIGH`, 0x01EE8000) | Loaded at 0x01E00000. |
| `execee host:file.elf`: the IOP reads the file from `host:` | `UPLOAD_*` into EE RAM directly below the loader, CRC-checked, then `EXECUTE`. ELF segments are checked (`elf_preflight`) to lie between 0x00100000 and the buffer, copied, BSS cleared, caches flushed. |
| Program runs as an EE thread (priority 64) with `struct sargs_start` arguments | The same. `argv[0]` is `devlink:program.elf`, followed by `--arg` values. |
| `execiop host:module.irx` | `run module.irx`: `SifExecModuleBuffer`; the response carries the module ID and result. |
| `reset`: kill the program, reset the IOP, re-exec ps2link | `RESET` (`0x0105`): the same, after the response. The loader thread runs at priority 30, above the program. |
| udptty | `devlink.irx` tty driver. |
| `host:` file system | Not yet (file commands `0x0400`–`0x04FF` are reserved). |
| Exception screens (EE, IOP `ioptrap`) | Not yet. |

### How the loader survives the program

A started program's crt0 sets up its own copy of libkernel: its
`SifInitRpc` moves the IOP's SIF command buffer to the program, and its timer
setup takes over the alarms `DelayThread` sleeps on. The loader therefore:

- prepares the EE thread, waits for the adapter to acknowledge the exact
  `EXECUTE` response sequence and detaches before starting the program.
  If the link drops or the one-second wait expires, the loader discards
  the dormant thread. The receipt alone does not confirm a successful launch.
  Once the program starts, the loader makes no SIF RPC call and does not sleep on timers
  (busy waits on the CPU cycle counter);
- registers a 64-byte mailbox with the module (`DL_PS2_SET_MAILBOX`). The
  module answers a host `RESET` itself and waits up to one second for its
  link acknowledgement before writing `DL_PS2_MAILBOX_RESET` there
  by SIF DMA; the loader's own SIF0 DMA handler wakes its reset thread
  (priority 0), which deletes the program's threads, resets the IOP and
  restarts the loader (ps2link's model);
- restarts with `ExecPS2` through `_dl_entry` (`loader/src/entry.S`), which
  restores the loader's `.data` saved at the first launch, so a restart starts
  with the same state as a fresh load.

While a program runs, the module answers `PING`, `GET_INFO`, `TTY_IN` and
`RESET`; other loader requests get `NOT_SUPPORTED` until the reset.

Memory: the loader occupies 0x01E00000 to about 0x01E3C000, the saved
`.data` the 64 KB below it, and uploads are buffered directly below that.

As with ps2link, the host can only reset a program that leaves the IOP
(no IOP reset) and the loader's memory (no heap or stack over 0x01DF0000)
alone.

## Open points

- IRX upload on hardware; behaviour with pads and memory cards active on the
  other port.
- Throughput measurement and poll pacing.
- `host:` file access and exception reporting.
- Handlers a program registers with the EE kernel (interrupts, DMA) survive a
  reset, as with ps2link.
