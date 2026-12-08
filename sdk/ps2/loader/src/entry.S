/* Loader entry point (before crt0's __start).
 *
 * The loader restarts itself with ExecPS2(_dl_entry), which re-enters the
 * image in memory without reloading it, so .data would keep the values of
 * the previous run (libc, libkernel's SIF and timer state, libdevlink).
 * On a fresh launch (dl_restart_flag still 0) the pristine .data is saved
 * below the loader; on a restart (flag 1) it is copied back. a0-a3 are
 * left alone for __start. */
	.set noreorder
	.text
	.global _dl_entry
	.ent _dl_entry
_dl_entry:
	la	$12, dl_restart_flag
	lw	$13, 0($12)
	la	$14, _fdata
	la	$15, _edata
	la	$24, _ftext - DL_DATA_BACKUP
	bnez	$13, 2f
	nop
1:	/* fresh launch: .data -> backup */
	sltu	$2, $14, $15
	beqz	$2, 3f
	nop
	lw	$25, 0($14)
	sw	$25, 0($24)
	addiu	$14, $14, 4
	b	1b
	addiu	$24, $24, 4
2:	/* restart: backup -> .data */
	sltu	$2, $14, $15
	beqz	$2, 3f
	nop
	lw	$25, 0($24)
	sw	$25, 0($14)
	addiu	$14, $14, 4
	b	2b
	addiu	$24, $24, 4
3:	sync
	j	__start
	nop
	.end _dl_entry
