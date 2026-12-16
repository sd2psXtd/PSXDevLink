/* Interrupt helpers, BIOS FlushCache tail call, the jump into an uploaded
   program, and (mid-boot) the resume into the BIOS shell entry. */
    .set noreorder
    .option pic0
    .text
    .globl dl_ps1_irq_off
    .ent dl_ps1_irq_off
dl_ps1_irq_off:
    mfc0    $v0, $12
    addiu   $t0, $zero, -2
    and     $t0, $t0, $v0
    mtc0    $t0, $12
    nop
    jr      $ra
    nop
    .end dl_ps1_irq_off

    .globl dl_ps1_irq_restore
    .ent dl_ps1_irq_restore
dl_ps1_irq_restore:
    mtc0    $a0, $12
    nop
    jr      $ra
    nop
    .end dl_ps1_irq_restore

    .globl dl_ps1_bios_flush_cache
    .ent dl_ps1_bios_flush_cache
dl_ps1_bios_flush_cache:
    /* This is a tail call to A(44h), using the caller's return address. */
    addiu   $t0, $zero, 0x00a0
    jr      $t0
    addiu   $t1, $zero, 0x0044
    .end dl_ps1_bios_flush_cache

    .globl dl_ps1_jump
    .ent dl_ps1_jump
dl_ps1_jump:
    /* o32: PC, GP, SP, argc in registers, argv on the caller's stack. */
    move    $t9, $a0
    move    $gp, $a1
    lw      $a1, 16($sp)
    move    $a0, $a3
    move    $sp, $a2
    move    $fp, $sp
    lui     $ra, %hi(dl_ps1_returned)
    addiu   $ra, $ra, %lo(dl_ps1_returned)
    jr      $t9
    nop
    .end dl_ps1_jump

dl_ps1_returned:
    /* Standalone applications own the machine after handoff. */
    b       dl_ps1_returned
    nop

#ifdef DL_PS1_MIDBOOT
#include "cartridge_layout.h"
    .globl dl_cartridge_resume
    .ent dl_cartridge_resume
dl_cartridge_resume:
    /* Return to the BIOS at the shell entry with the CPU state saved by the
       mid-boot handler. The caller restored the peripherals it used. */
    .set noat
    mtc0    $zero, $7                             /* No breakpoints. */
    lui     $k0, (DL_CART_SAVE_AREA >> 16)
    ori     $k0, $k0, (DL_CART_SAVE_AREA & 0xffff)
    lw      $k1, DL_CART_SAVE_HI($k0)
    nop
    mthi    $k1
    lw      $k1, DL_CART_SAVE_LO($k0)
    nop
    mtlo    $k1
    lw      $k1, DL_CART_SAVE_SR($k0)
    nop
    mtc0    $k1, $12                              /* Exception-time SR, IEc clear. */
    nop
    lw      $1, 4($k0)
    lw      $2, 8($k0)
    lw      $3, 12($k0)
    lw      $4, 16($k0)
    lw      $5, 20($k0)
    lw      $6, 24($k0)
    lw      $7, 28($k0)
    lw      $8, 32($k0)
    lw      $9, 36($k0)
    lw      $10, 40($k0)
    lw      $11, 44($k0)
    lw      $12, 48($k0)
    lw      $13, 52($k0)
    lw      $14, 56($k0)
    lw      $15, 60($k0)
    lw      $16, 64($k0)
    lw      $17, 68($k0)
    lw      $18, 72($k0)
    lw      $19, 76($k0)
    lw      $20, 80($k0)
    lw      $21, 84($k0)
    lw      $22, 88($k0)
    lw      $23, 92($k0)
    lw      $24, 96($k0)
    lw      $25, 100($k0)
    lw      $28, 112($k0)
    lw      $29, 116($k0)
    lw      $30, 120($k0)
    lw      $31, 124($k0)
    lw      $k0, DL_CART_SAVE_EPC($k0)
    nop
    jr      $k0
    .word   0x42000010                            /* rfe: pop the pre-exception mode. */
    .set at
    .end dl_cartridge_resume
#endif
