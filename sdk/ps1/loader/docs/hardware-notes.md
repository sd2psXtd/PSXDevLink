# Hardware notes

Lessons from bringing the cartridge up on a PAL PS1 (BIOS v3.0E, SCPH-5502
class) with an XStation. Each cost a flash cycle; keep them in mind.

1. **DCIC needs KD.** `0xC1800000` arms an execution breakpoint that never
   fires on hardware because the PS1 runs in kernel mode; `0xE1800000` works.
   PCSX-Redux does not model KD/UD.
2. **The GPU is cold at mid-boot.** Right after the BIOS kernel init, GPUSTAT
   reports busy for long stretches. v3 waited, then dropped GP0 words, which
   desynchronised the command stream (garbage on screen, loader stuck). v4
   resets the GPU write-only, lets it settle, never drops a word and switches
   to fixed-delay pacing after 16 missed ready polls (log: "PACED WRITES").
3. **TV/grabber overscan** hides the top lines: the text console keeps 16
   lines and 8 pixels of margin.
4. **Load delay slots.** LLVM 19/21 emit hazards for MIPS I; use LLVM ≥ 22
   (see ../README.md). `check_isa.py` enforces it.
5. **`rfe`** is not accepted by LLVM's assembler: `.word 0x42000010`.
6. **clang `teq`.** Division emits a MIPS II trap unless
   `-mno-check-zero-division` is given (in the toolchain file).
7. **BIOS stack at the shell entry**: SP is about `0x801ffdc8`; the monitor
   stack and save area stay below it so that the fallback can resume the BIOS.
8. **First link after power-on** sometimes calibrates at 0x88, drops once and
   relinks at 0x12. It recovers by itself.

Measured: loader answers about 5 s after power-on; 8.9 KiB/s upload at reload
0x12; the MMCE Suite (356 KiB) deploys in about 38 s.
