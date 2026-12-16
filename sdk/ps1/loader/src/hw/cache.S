/* Instruction cache flush without BIOS services (KSEG1, tag-test mode),
   usable from the cartridge before the kernel exists. */
    .set noreorder
    .option pic0
    .section .text.raw_cache, "ax", @progbits
    .globl dl_ps1_raw_flush_cache
    .ent dl_ps1_raw_flush_cache
dl_ps1_raw_flush_cache:
    /* Execute the tag maintenance from KSEG1. It is also callable from
       the ROM before the BIOS establishes its syscall vectors. */
    lui     $t0, 0xa000
    lui     $t1, %hi(uncached_flush)
    addiu   $t1, $t1, %lo(uncached_flush)
    or      $t1, $t1, $t0
    jr      $t1
    nop
uncached_flush:
    mfc0    $t3, $12
    lui     $t0, 0xfffe
    mtc0    $zero, $12
    lui     $t1, 0x0001
    ori     $t2, $t1, 0xe90c
    sw      $t2, 0x0130($t0)                       /* BIU tag-test mode. */
    mtc0    $t1, $12                               /* Isolate cache, IRQs off. */
    move    $t4, $zero
    addiu   $t5, $zero, 4096
1:
    sw      $zero, 0($t4)
    addiu   $t4, $t4, 16                           /* One store per I-cache line. */
    bne     $t4, $t5, 1b
    nop
    mtc0    $zero, $12
    ori     $t2, $t1, 0xe988
    sw      $t2, 0x0130($t0)                       /* Normal PS1 cache and scratchpad. */
    mtc0    $t3, $12
    nop
    jr      $ra
    nop
    .end dl_ps1_raw_flush_cache
