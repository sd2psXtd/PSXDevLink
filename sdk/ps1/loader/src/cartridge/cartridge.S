/* DEV0 expansion ROM: header, pre-boot entry, mid-boot breakpoint hook and
   the monitor payload copy. See docs/cartridge.md. */
#include "cartridge_layout.h"
    .set noreorder
    .option pic0
    .section .dev0_header, "a", @progbits
dev0_header:
    /* No post-boot entry: retail BIOSes call it only after the shell exits,
       which needs a disc. The pre-boot entry below gets control instead. */
    .space 0x80, 0
    .word dl_cartridge_preboot
    .asciz "Licensed by Sony Computer Entertainment Inc."
    .space 0x100 - (. - dev0_header), 0

    .section .cartridge_entry, "ax", @progbits
    .globl dl_cartridge_preboot
    .ent dl_cartridge_preboot
dl_cartridge_preboot:
#ifdef DL_CARTRIDGE_PREBOOT
    /* Pre-boot mode: take the machine before the BIOS kernel exists.
       Only freestanding applications work in this mode. */
    lui     $t2, 0xbf80
    sh      $zero, 0x1074($t2)
    b       dl_cartridge_start
    nop
#else
    /* Mid-boot mode: let the BIOS initialize its kernel and take over at
       the shell entry (0x80030000) through a COP0 execution breakpoint.
       The debug exception vector 0x80000040 is not used by the kernel.
       Copy the four-word trampoline there through KSEG1. */
    lui     $t0, %hi(dl_cartridge_trampoline)
    addiu   $t0, $t0, %lo(dl_cartridge_trampoline)
    lui     $t1, 0xa000
    or      $t0, $t0, $t1                         /* Uncached cartridge reads. */
    ori     $t1, $t1, 0x0040
    addiu   $t3, $t0, 16
1:
    lw      $t2, 0($t0)
    addiu   $t0, $t0, 4
    sw      $t2, 0($t1)
    bne     $t0, $t3, 1b
    addiu   $t1, $t1, 4
    mtc0    $zero, $7                             /* DCIC off while arming. */
    lui     $t0, 0x8003
    mtc0    $t0, $3                               /* BPC = shell entry. */
    addiu   $t0, $zero, -1
    mtc0    $t0, $11                              /* BPCM = exact match. */
    lui     $t0, 0xe180                           /* TR|UD|KD|PCE|DE: the PS1 runs */
    mtc0    $t0, $7                               /* in kernel mode, so KD is needed. */
    jr      $ra                                   /* Continue the BIOS boot. */
    nop
#endif
    .end dl_cartridge_preboot

#ifndef DL_CARTRIDGE_PREBOOT
    /* Copied to 0x80000040; runs in the debug exception context. */
dl_cartridge_trampoline:
    lui     $k0, %hi(dl_cartridge_midboot)
    addiu   $k0, $k0, %lo(dl_cartridge_midboot)
    jr      $k0
    nop

    .globl dl_cartridge_midboot
    .ent dl_cartridge_midboot
dl_cartridge_midboot:
    /* The kernel is fully initialized. Disarm the breakpoint and save the
       shell-entry CPU state so the monitor can resume the BIOS boot when it
       finds neither a DevLink adapter nor a BOOT.EXE. Interrupts stay off
       (the exception cleared IEc). */
    mtc0    $zero, $7
    .set noat
    lui     $k0, (DL_CART_SAVE_AREA >> 16)
    ori     $k0, $k0, (DL_CART_SAVE_AREA & 0xffff)
    sw      $1, 4($k0)
    sw      $2, 8($k0)
    sw      $3, 12($k0)
    sw      $4, 16($k0)
    sw      $5, 20($k0)
    sw      $6, 24($k0)
    sw      $7, 28($k0)
    sw      $8, 32($k0)
    sw      $9, 36($k0)
    sw      $10, 40($k0)
    sw      $11, 44($k0)
    sw      $12, 48($k0)
    sw      $13, 52($k0)
    sw      $14, 56($k0)
    sw      $15, 60($k0)
    sw      $16, 64($k0)
    sw      $17, 68($k0)
    sw      $18, 72($k0)
    sw      $19, 76($k0)
    sw      $20, 80($k0)
    sw      $21, 84($k0)
    sw      $22, 88($k0)
    sw      $23, 92($k0)
    sw      $24, 96($k0)
    sw      $25, 100($k0)
    sw      $28, 112($k0)
    sw      $29, 116($k0)
    sw      $30, 120($k0)
    sw      $31, 124($k0)
    mfc0    $k1, $12
    nop
    sw      $k1, DL_CART_SAVE_SR($k0)
    mfc0    $k1, $14
    nop
    sw      $k1, DL_CART_SAVE_EPC($k0)
    mfhi    $k1
    sw      $k1, DL_CART_SAVE_HI($k0)
    mflo    $k1
    sw      $k1, DL_CART_SAVE_LO($k0)
    .set at
    b       dl_cartridge_start
    nop
    .end dl_cartridge_midboot
#endif

    .ent dl_cartridge_start
dl_cartridge_start:
    /* Boot firmware already mapped DEV0 and main RAM. Copy the monitor to
       RAM and enter it; the monitor needs no BIOS services. */
    lui     $t0, %hi(dl_cartridge_payload)
    addiu   $t0, $t0, %lo(dl_cartridge_payload)
    lui     $t1, %hi(dl_cartridge_payload_end)
    addiu   $t1, $t1, %lo(dl_cartridge_payload_end)
    lui     $t2, 0xa000
    or      $t0, $t0, $t2                         /* Uncached cartridge reads. */
    or      $t1, $t1, $t2
    lui     $t3, %hi(psx_monitor_load)
    addiu   $t3, $t3, %lo(psx_monitor_load)
    or      $t3, $t3, $t2                         /* Uncached RAM writes. */
1:
    lw      $t4, 0($t0)
    addiu   $t0, $t0, 4
    sw      $t4, 0($t3)
    bne     $t0, $t1, 1b
    addiu   $t3, $t3, 4
    jal     dl_ps1_raw_flush_cache
    nop
    lui     $t0, %hi(psx_monitor_entry)
    addiu   $t0, $t0, %lo(psx_monitor_entry)
    jr      $t0
    nop
    .end dl_cartridge_start
