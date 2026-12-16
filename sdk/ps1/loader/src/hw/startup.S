/* RAM image entry: stack, BSS clear, dl_ps1_main. */
    .set noreorder
    .option pic0
    .section .entry, "ax", @progbits
    .globl _dl_start
    .ent _dl_start
_dl_start:
    /* Preserve the incoming argument registers for application builds. */
    lui     $sp, %hi(__dl_stack_top)
    addiu   $sp, $sp, %lo(__dl_stack_top)
    addiu   $sp, $sp, -16
    move    $fp, $zero
    move    $gp, $zero
    lui     $t0, %hi(__dl_bss_start)
    addiu   $t0, $t0, %lo(__dl_bss_start)
    lui     $t1, %hi(__dl_bss_end)
    addiu   $t1, $t1, %lo(__dl_bss_end)
1:
    beq     $t0, $t1, 2f
    nop
    sw      $zero, 0($t0)
    b       1b
    addiu   $t0, $t0, 4
2:
    jal     dl_ps1_main
    nop
3:
    b       3b
    nop
    .end _dl_start
