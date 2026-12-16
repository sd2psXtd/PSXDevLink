# Cartridge boot

## DEV0 header (`src/cartridge/cartridge.S`, `ld/cartridge.ld`)

The BIOS calls two optional hooks in the expansion ROM at `0x1F000000`, each
guarded by the string "Licensed by Sony Computer Entertainment Inc.":

| Offset | Hook | Used |
|---|---|---|
| `0x00` / `0x04` | Post-boot: after the shell **exits** | No: the retail shell never exits without a disc |
| `0x80` / `0x84` | Pre-boot: right after reset, before the kernel exists | Yes, as the entry of both variants |

## Mid-boot (default)

The pre-boot hook only prepares a takeover and returns to the BIOS:

1. Copy a four-word trampoline to the debug exception vector `0x80000040`
   (the kernel does not use it).
2. Arm a COP0 execution breakpoint: `BPC = 0x80030000` (shell entry),
   `BPCM = 0xffffffff`, `DCIC = 0xE1800000` (TR | UD | **KD** | PCE | DE).
   KD (bit 29, "break in kernel mode") is essential: the PS1 runs entirely in
   kernel mode. PCSX-Redux ignores KD/UD, so only hardware catches its absence.
3. When the BIOS jumps into the shell, the breakpoint fires. The handler
   (`dl_cartridge_midboot`) disarms DCIC, saves r1-r31 (except k0/k1), SR, EPC,
   HI and LO at `DL_CART_SAVE_AREA`, copies the monitor to `0x801e0000`,
   flushes the cache and enters it. The kernel is fully initialised: A0/B0/C0
   tables, exception handler, heap.

`dl_cartridge_resume` (fallback) reverses step 3: it restores the registers and
SR and returns to EPC (`0x80030000`) with `rfe`, so the BIOS boots normally
(Sony logo, disc, or the XStation menu).

## Pre-boot variant

`devlink-ps1-preboot.rom` enters the monitor straight from the pre-boot hook.
No kernel exists: only freestanding programs work (the MMCE Suite does, the
patcher launcher and most homebrew do not), and there is no fallback.

## Flashing

The MMCE Suite flashes cheat cartridges from an MMCE card: copy the `.rom` to
the card (for example `DevLink/`), start the Suite (deploy it over DevLink, or
from another loader), then Cheat Devices → Flash ROM Image. The Suite backs up
the current contents to `CheatDevices/<family>-<crc>.bin` first. If a ROM does
not boot, disable the cartridge with its switch, start the Suite another way
and flash the backup or a known-good image.
