# PS2 EE ELF preflight

This standalone, host-testable parser describes a deliberately narrow subset of complete ELF32 little-endian MIPS fixed-address executables. It checks every program-header table entry, up to 16 total, and records up to 16 PT_LOAD segments. It requires equal physical and virtual addresses, canonical addresses below 32 MiB, nonoverlapping memory extents, valid file extents, standard alignment, and an aligned entry inside file-backed executable bytes. Other valid PS2 ELFs may be rejected. The caller must supply the actual allowed range and reserve all launcher, stack, buffer and other live regions. It must keep the entire image immutable between validation and any later use; validation of one file does not establish safety of a different file or path.

This produces a plan only: it does not read a device, load, clear BSS, start a thread, flush caches, obtain GP, or call PS2SDK. No callback or mock here is a console loader. Before connecting this to SifLoadElf, establish that the exact immutable image is what the IOP reads and verify that the loader's actual destination and ancillary writes match these checks. A host: implementation must service IOP requests concurrently. SDK cross-build and hardware validation remain outstanding.

The existing project research pins [PS2Link's EE executor](https://github.com/ps2dev/ps2link/blob/b815f41adbb51708a76ba6a81b9929ae6327f08e/ee/cmdHandler.c) and [PS2SDK's loadfile API](https://github.com/ps2dev/ps2sdk/blob/b5d743054883c9b7cd2923ce1c123c0e74a0e7a8/ee/kernel/include/loadfile.h). The available upstream references describe the execution boundary, not a proof that this subset exactly matches the IOP loader; the latter remains an integration prerequisite.

Native test from this directory:

```
cc -std=c99 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined elf_preflight.c test_elf_preflight.c -o /tmp/ps2-elf-test
/tmp/ps2-elf-test
```
