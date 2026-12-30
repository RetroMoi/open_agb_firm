/*
 * Minimal Thumb integration ROM for the virtual link-cable shim.
 * The emulator test patches the six stub entries below as if they were the
 * Pokémon link functions (via tools/emu/link_cable.py), then runs two copies
 * in lockstep over the KEYCNT link channel + VirtualMedium.
 *
 * IWRAM contract (read by test_link_cable.py):
 *   0x03003E00 u8  shouldAdvance
 *   0x03003E10 u16 sendCmd[8] (4 u32 commands)
 *   0x03003E40 u16 recvCmds[32]
 *   0x03003F00 u8  fake gWirelessCommType
 *   0x03004000 u8  gLink (0xFC0 bytes)
 *   0x03000000 u32 log: [0]=enable/disable cleared, [1]=mpid tail result,
 *                       [2]=mpid normal result, [3]=last LinkMain1 status,
 *                       [4]=next command counter
 *   0x08002000 u32 hook/address table (see table below)
 */
	.syntax unified
	.arm
	.global _start
_start:
	ldr	r0, =thumb_start
	bx	r0
	.ltorg

	.thumb
	.thumb_func
thumb_start:
	// wct = 1 -> GetMultiplayerId must tail-call fake_rfu_mpid (returns 0x77).
	ldr	r4, =0x03003F00
	movs	r0, #1
	strb	r0, [r4]
	bl	fn_mpid
	ldr	r5, =0x03000000
	str	r0, [r5, #4]
	// wct = 0 -> normal GetMultiplayerId result (0 without a peer).
	movs	r0, #0
	strb	r0, [r4]
	bl	fn_mpid
	str	r0, [r5, #8]
	// EnableSerial trap must zero gLink (pre-fill [0] and [0xFBF] with 0xAA).
	ldr	r6, =0x03004000
	movs	r0, #0xAA
	strb	r0, [r6]
	ldr	r3, =0x03004FBF
	strb	r0, [r3]
	bl	fn_enable
	// log[0] = gLink[0] after EnableSerial (must be 0, cleared by the hook).
	ldrb	r0, [r6]
	str	r0, [r5, #0]
	// shouldAdvance = 1 for every LinkMain1 call (search/advance).
	ldr	r7, =0x03003E00
	movs	r0, #1
	strb	r0, [r7]
	// command counter at log[4] = 0 (zeroed by emulator IWRAM init).
	movs	r0, #0
	str	r0, [r5, #16]

main_loop:
	// Wait for scanline 160 (once per frame).
	ldr	r1, =0x04000006
wait_vcount:
	ldrh	r0, [r1]
	cmp	r0, #160
	bne	wait_vcount

	// Keep shouldAdvance = 1 before each call.
	movs	r0, #1
	strb	r0, [r7]
	// LinkMain1(&adv, &sendCmd, &recvCmds)
	ldr	r0, =0x03003E00
	ldr	r1, =0x03003E10
	ldr	r2, =0x03003E40
	bl	fn_lm1
	// log[3] = status
	ldr	r5, =0x03000000
	str	r0, [r5, #12]

	// If gLink[1] == 4 and sendCmd[0..3] are all zero, submit the next
	// command word-set: word_i = 0x40000000 | (counter<<8) | i.
	ldr	r6, =0x03004000
	ldrb	r0, [r6, #1]
	cmp	r0, #4
	bne	main_loop
	ldr	r1, =0x03003E10
	ldr	r2, [r1]
	ldr	r3, [r1, #4]
	orrs	r2, r3
	ldr	r3, [r1, #8]
	orrs	r2, r3
	ldr	r3, [r1, #12]
	orrs	r2, r3
	bne	main_loop

	ldr	r3, [r5, #16]
	lsls	r2, r3, #8
	ldr	r0, =0x40000000
	orrs	r2, r0
	str	r2, [r1]
	adds	r2, r2, #1
	str	r2, [r1, #4]
	adds	r2, r2, #1
	str	r2, [r1, #8]
	adds	r2, r2, #1
	str	r2, [r1, #12]
	adds	r3, r3, #1
	str	r3, [r5, #16]
	b	main_loop

	.ltorg

	.org	0x400
	.balign 4
	.thumb_func
fn_disable:
	bx	lr
	.space	0x40, 0

	.balign 4
	.thumb_func
fn_enable:
	bx	lr
	.space	0x40, 0

	.balign 4
	.thumb_func
fn_lm1:
	bx	lr
	.space	0x40, 0

	.balign 4
	.thumb_func
fn_mpid:
	bx	lr
	.space	0x40, 0

	.balign 4
	.thumb_func
fn_lm2:
	bx	lr
	.space	0x48, 0

	.balign 4
	.thumb_func
fn_siomsi:
	bx	lr
	.space	0x08, 0

	.balign 4
	.thumb_func
fake_rfu_mpid:
	movs	r0, #0x77
	bx	lr

	.ltorg

	// Fixed table at 0x08002000 read by the test script.
	.org	0x2000
	.word	fn_disable, fn_enable, fn_lm1, fn_mpid, fn_lm2, fn_siomsi
	.word	0x03004000, 0x03003F00, 0x03003E00, 0x03003E10, 0x03003E40
	.word	0x03000000, fake_rfu_mpid
