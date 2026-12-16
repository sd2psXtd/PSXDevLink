# Architecture

## Boot paths

```
cartridge (mid-boot, default)            EXE
  BIOS reset -> pre-boot hook             another loader starts devlink-ps1.exe
  arm COP0 breakpoint on 0x80030000             |
  BIOS initialises its kernel                   |
  shell entry -> debug exception                |
  save CPU state, copy monitor to RAM           |
        \__________________ dl_ps1_main (src/loader/main.c) ___/
```

Cartridge details: [cartridge.md](cartridge.md).

## Monitor loop (`src/loader/main.c`)

1. Save peripherals (`launch.c`), bring up the text console (`src/hw/text.c`),
   print the banner (kernel state, shell entry, GPU status, memory map).
2. Poll the DevLink adapter through the PS1 SDK device (`dl_device`, from
   `sdk/ps1`), starting on slot 2
   (`DL_PS1_START_SLOT`). The device finds the adapter, keeps the session,
   calibrates the SIO0 reload after each link-up, answers `GET_INFO` and
   `PING`, and carries TTY: every screen log line is also sent to the host
   (`dl_log_copy`). Details: PSXDevLink `docs/ps1-sdk.md`.
3. Everything else goes to the launcher handler (`src/core/launcher.c`):
   `UPLOAD_BEGIN`, `UPLOAD_DATA` events (219 bytes each, no per-chunk
   response), `UPLOAD_END`, `UPLOAD_ABORT`, `GET_STATUS` and `EXECUTE`. The EXE
   is streamed through `src/core/psx_exe.c`, which validates the header,
   ranges, stack and CRC before anything is executed. A new console session
   resets the launcher.
4. `EXECUTE`: the program starts only after its response was acknowledged on
   the link (`dl_ps1_launcher_take_execution`) and TTY output is flushed. Then
   restore SIO0, timer 2 and the interrupt mask, flush the instruction cache,
   jump with PC/GP/SP and the o32 argument vector.
5. Mid-boot cartridge only: if no adapter answers in either slot within
   `DL_PS1_FALLBACK_MS` (3 s), `fallback.c` runs (below).

## Fallback (`src/loader/fallback.c`, mid-boot only)

1. MMCE slot 1, then slot 2 (ps1-mmce SDK `mcfs_*`): `BOOT.EXE` is read twice,
   first for size and CRC, then through the same `psx_exe` validation as a
   DevLink upload. Application RAM is only written after the header checks;
   a failure after that stops with a message (the shell image is gone).
2. Otherwise restore the peripherals and `dl_cartridge_resume` (`src/hw/handoff.S`)
   reloads the saved registers and returns to the shell entry with `rfe`.

## Memory map

| Range | Use |
|---|---|
| `0x80000000-0x8000ffff` | BIOS kernel; `0x80000040` debug vector (mid-boot trampoline) |
| `0x80010000-0x801dffff` | Application RAM (uploaded EXE code, data, BSS) |
| `0x801e0000-…` | Monitor image + BSS (`DL_PSX_MONITOR_START`, about 48 KiB with the SDK); `devlink-ps1-low.exe` uses `0x801c0000` |
| `…-0x801fef00` | Cartridge monitor stack (EXE build: `0x801fff00`) |
| `0x801ff000-0x801ff090` | Mid-boot register save area (`DL_CART_SAVE_AREA`) |
| `0x801ffdc0-0x801fffff` | BIOS frames at the shell entry; must survive for the resume |

An uploaded program may put its stack above the monitor's BSS
(`reclaimable_stack_start`): the monitor no longer runs after the hand-off.

## Protocol

See the [shared protocol](../../../../docs/protocol.md). First byte `0x8D` selects DevLink on the memory-card
bus. Frames are 21–256 bytes; an exchange lasts as long as the longer of the
two frames, which both sides know after 15 bytes.
