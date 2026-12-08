# DevLink on the memory-card bus

## Identifier survey

**`0x8D` is a provisional top-level selection byte.** The sources below contain
no conflicting top-level assignment. This is a scoped result, and the initial
wire experiments are limited to directly connected retail-console ports. A
launcher should require a complete, validated DevLink HELLO before offering
upload or execution. An ACK alone is insufficient to identify the peer.

| First byte | Where it is used |
|---|---|
| `0x01` | Standard controller. The sd2psXtd PS2 dispatcher also uses a first byte of `0x01` as its cue for temporary PS1 mode. |
| `0x21` | Net Yaroze access card and PS2 multitap. The PS2SDK multitap driver sends `0x21` when selecting a sub-slot. |
| `0x61` | PS2 DVD remote receiver. |
| `0x81` | Standard memory-card traffic, including PS1 card extensions. PicoMemcard checks `0x81` first and uses the next byte for commands including GameID `0x21`. |
| `0x81`–`0x84` | PS1 multitap card sub-slots as described by PSX-SPX. |
| `0x8B` | PS2 MMCEMAN header. The public MMCEMAN command and filesystem protocol both use this identifier. |
| `0x8D` | No assignment in the reviewed PSX-SPX table, PicoMemcard dispatcher, sd2psXtd PS1/PS2 dispatchers, or public MMCEMAN command and filesystem headers. |

8BitMods documents GameID and MMCE compatibility for MemCard PRO products. The
public MMCE protocol covers that interface. The full MemCard PRO firmware and
any private bus extensions remain unverified. PSX-SPX describes the Joytech
Smart Card adapter as behaving like a standard card and describes Datel VMEM as
connected to the expansion port with unknown storage access details. Other
third-party implementations and multitap passthrough remain unverified.

## Physical exchange

The console owns the clock and polls even when outgoing data is idle. After
selection, the adapter leaves DAT idle for the first byte as the console clocks
out the identifier. The adapter must have the reply ready in RAM before this
exchange. Once it recognizes the identifier, it queues the first reply byte
(`D`) before permitting the console to clock byte 1. Frames are 21–256
bytes. On PS1 both sides know the exchange length (the longer of the two
frames) after 15 bytes and the adapter stops acknowledging after it; PS2
always clocks 256 bytes ([protocol](protocol.md#sio-frames)). An early deselect or timeout abandons the
frame without advancing the link. ACK pacing and abort detection belong to each
physical backend.

PS1 SIO0 uses shared controller/card selection and DAT lines, an open-drain
reply on the existing sd2psXtd PS1 backend, and a per-byte ACK to request more
clocks. The SDK waits for this signal with a spin limit and finishes on the
last byte of the exchange. The firmware uses the PS1MMCE fast ACK (ACK PIO
clock divider 24), which lets the console calibrate SIO0 reloads well below
the standard 0x88 (about 0x12 on the rig).

PS2 launches each IOP SIO2 transfer from a queue entry. The PS2SDK MCMAN
source uses two size fields with shifts 8 and 18 and nine-bit masks, and maps
the two physical memory-card ports to SIO2 ports 2 and 3. MMCEMAN's SIO2
driver independently defines both as nine-bit fields and uses 256-byte DMA
entries separately in each direction. Older ps2tek notes label one field
unused and show seven bits for the other. The 256-byte full-duplex DevLink
exchange is plausible based on the driver evidence. Confirm it on hardware,
including clock count, TX/RX alignment, ACK policy, SIO2 completion and
timeouts. An IOP module should use SIO2MAN arbitration when possible and keep
DMA/PHY ownership within each bounded exchange. The PS2 PIO writer's ACK stays
low through most of each byte and rises before the final clock edge.

## sd2psXtd integration

The [current worktree](../firmware/mmce-fs/) uses `feat/mmce_fs` at
`ecb88300dcda9b1e1d92c0dbb0f376c9d5a648f6`. The [earlier worktree](../firmware/gui-v2/)
uses `feat/GUI_v2` at `9b36a3f76f1080f33d7bb6fa936ef25d8367c453`. The table
below pins the `develop` revision used for the initial collision and protection
survey. The [project layout](../README.md#project-layout) lists the preserved
UF2 images.

- Select **Boot Mode → DevLink** with **DevLink Bus → PS1** or **PS2**.
  The corresponding INI keys are `[General] Mode=DevLink` and
  `DevLinkBus=PS1` or `DevLinkBus=PS2`. The mode owns its own PIO and
  USB lifecycle alongside the normal modes.
- The standalone responder draws its PS1/PS2 PIO timing from the existing
  programs. Core 1 prepares the outgoing packet before the address and
  completes it only after the full exchange. Core 0 handles USB records and
  bounded inter-core queues. PS1 uses open-drain outputs.
- The dedicated retail PS2 path keeps DAT high impedance and lets ACK pull
  low during the beginning of a standard `0x81 0x11` probe. A completed
  probe authorizes one subsequent DevLink transaction within 25 ms.
  The launcher issues this probe on the same slot immediately before each
  custom poll while it owns SIO2.
- DevLink Mode keeps the normal serial console (CDC 0, log and commands,
  picotool reset interface) and adds a second CDC port for DevLink records
  (CDC 1, interface string "PSX DevLink"; `usbmodem…4` on macOS). It is
  entered with `set mode devlink [ps1|ps2]` on the console, has no menu
  entry, and stays saved until `set mode ps1|ps2` (sd2psx `feature/v2`,
  254ea3b). DTR on the data port opens the connection and the host waits
  for link-up. A USB disconnect or console session replacement invalidates
  queued traffic. If the console session changes while DTR is still asserted
  the host must reopen the port. MCA and MSC use their own profiles.
- Buffers (sd2psx `feature/v2`, 2026-12-08): the bridge queues, link state
  and frame buffers (24 KB) live in the card image buffer, which DevLink mode
  does not use (`bigmem` on PSRAM builds, `cache` otherwise;
  `src/devlink/shared.h`), and are cleared when the mode ends. Firmware RAM
  is 84 % instead of 93 %.
- Backlog: console-to-host records that arrive while no host has the data
  port open are kept in PSRAM (32768 slots of 256 bytes, 8 MB) and delivered
  first on the next connection; without PSRAM, 32 records in RAM. Each slot
  is one DMA with a 2 ms timeout; a PSRAM failure disables the backlog
  instead of stalling core 0. PSRAM is initialised in DevLink mode for this.

## Build the `mmce_fs` images

From the project root, configure fresh build directories with CMake, Ninja,
Arm GNU Toolchain and `picotool` available. The moved worktrees' previous
CMake caches still point to their original locations.

```sh
cmake -G Ninja -S firmware/mmce-fs -B build/firmware/local-sd2psx \
  -DVARIANT=SD2PSX -DDEBUG_USB_UART=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build/firmware/local-sd2psx

cmake -G Ninja -S firmware/mmce-fs -B build/firmware/local-pmczero \
  -DVARIANT=PMCZero -DCMAKE_BUILD_TYPE=Release
cmake --build build/firmware/local-pmczero
```

If CMake needs an explicit tool location, set `PICO_TOOLCHAIN_PATH` to the
Arm toolchain's `bin` directory and `picotool_DIR` to the directory containing
`picotoolConfig.cmake` when configuring.

The firmware build normally downloads the PS1, PS2 and arcade game databases.
If the downloads are unavailable, the build also accepts same-date cached ARM
objects named `gamedb*_YYYYMMDD.o` in the CMake build directory's `database/`
subdirectory. The previous builds under `firmware/mmce-fs/build/` retain those
objects. Both board builds were verified from the relocated source using those
cached database objects.

## Hardware checks before freezing the format

- On each PS1 slot with its paired controller connected, capture
  `SEL`, `CLK`, `CMD`, `DAT`, and `ACK`. Confirm that DAT idles through
  `0x8D`, the first reply byte is correctly aligned, and short
  and 256-byte exchanges succeed at the calibrated rate. Repeat with the adapter option disabled and
  across early deselect and immediate reselection.
- On PS2, capture a cold boot before and after the standard probe. Verify
  pre-probe and disabled `0x8D` are ignored, confirm the normal probe changes
  the electrical state, and measure both directions across a 256-byte queue
  entry. Test both direct slots and representative retail FAT and Slim
  revisions. Include DECKARD systems before claiming general Slim support.
- Check clean timeout when the device is absent and safe rejection of wrong
  magic, invalid CRC and incomplete transactions. Exercise link recovery
  after console reset, USB unplug and mode switches.
- Verify standard card detection/read/write, PS1 GameID, MMCEMAN operations,
  and existing USB profiles. Sample MemCard PRO variants and PS1/PS2
  multitaps with DevLink unavailable before broadening compatibility claims.

## Source revisions and licenses

The sources below were inspected as references. The exchange code is original.

| Source | Pinned revision and licensing |
|---|---|
| PSX-SPX device addressing, controller/ACK timing, multitap and third-party cards | [Controller and memory-card notes](https://github.com/psx-spx/psx-spx.github.io/blob/6d7d1bc106a7e0b616b0330fe58401ab1ba57f0f/docs/controllersandmemorycards.md) and [repository copyright note](https://github.com/psx-spx/psx-spx.github.io/blob/6d7d1bc106a7e0b616b0330fe58401ab1ba57f0f/README.md). No reuse license is asserted by that repository. |
| sd2psXtd firmware `develop` | [PS1 dispatcher](https://github.com/sd2psXtd/firmware/blob/bc6f5285ff9c5029abe0a1013735aeaf80ebc178/src/ps1/ps1_memory_card.c), [PS2 dispatcher](https://github.com/sd2psXtd/firmware/blob/bc6f5285ff9c5029abe0a1013735aeaf80ebc178/src/ps2/card_emu/ps2_memory_card.c), [PS2 PIO protection](https://github.com/sd2psXtd/firmware/blob/bc6f5285ff9c5029abe0a1013735aeaf80ebc178/src/ps2/card_emu/ps2_card_backend_pio.c), [USB descriptors](https://github.com/sd2psXtd/firmware/blob/bc6f5285ff9c5029abe0a1013735aeaf80ebc178/src/usb/usb_descriptors.c). [GPL version 3 license text](https://github.com/sd2psXtd/firmware/blob/bc6f5285ff9c5029abe0a1013735aeaf80ebc178/LICENSE.txt). |
| PicoMemcard | [Bus dispatcher](https://github.com/dangiu/PicoMemcard/blob/9ea646810366574740b03e3211b655de870a03dc/src/memcard_simulator.c), [GPL version 3 license text](https://github.com/dangiu/PicoMemcard/blob/9ea646810366574740b03e3211b655de870a03dc/LICENSE). |
| MMCEMAN `v2.1.1` | [Command protocol](https://github.com/ps2-mmce/mmceman/blob/979dd77e61f44cb9dfdfe76d255d829fa833ed92/docs/MMCE%20CMD%20Protocol.md), [filesystem protocol](https://github.com/ps2-mmce/mmceman/blob/979dd77e61f44cb9dfdfe76d255d829fa833ed92/docs/MMCE%20FS%20Protocol.md), [SIO2 transfer implementation](https://github.com/ps2-mmce/mmceman/blob/979dd77e61f44cb9dfdfe76d255d829fa833ed92/mmceman/src/mmce_sio2.c), [SIO2 register definitions](https://github.com/ps2-mmce/mmceman/blob/979dd77e61f44cb9dfdfe76d255d829fa833ed92/mmceman/include/sio2regs.h). [MIT repository license](https://github.com/ps2-mmce/mmceman/blob/979dd77e61f44cb9dfdfe76d255d829fa833ed92/LICENSE). The register header carries an AFL-2.0 notice. |
| PS2SDK MCMAN and multitap | [Memory-card SIO2 packet setup](https://github.com/ps2dev/ps2sdk/blob/bdea152051ddc63a4ab2ab282df7df1ee2014721/iop/memorycard/mcman/src/mcsio2.c), [multitap driver](https://github.com/ps2dev/ps2sdk/blob/bdea152051ddc63a4ab2ab282df7df1ee2014721/iop/system/mtapman/src/freemtap.c), [AFL-2.0](https://github.com/ps2dev/ps2sdk/blob/bdea152051ddc63a4ab2ab282df7df1ee2014721/LICENSE). |
| ps2tek SIO2 reference | [Pinned notes](https://github.com/psi-rockin/ps2tek/blob/1c9166066c3ab9ad089a4d12088acaa9476df4b6/index.html). No license file was published in that revision. |
| 8BitMods MemCard PRO documentation | [MemCard PRO](https://8bitmods.com/memcard-pro-for-playstation-1-red-frost/) and [PRO2](https://8bitmods.com/memcard-pro2-for-ps2-and-ps1-charcoal-black/) vendor product pages, consulted 2026-12-03. Public firmware source and a firmware license are unavailable from these pages. |
