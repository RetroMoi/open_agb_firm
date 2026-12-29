/*
 * Minimal ARM test ROM for traps executed in IRQ mode with LR (r14) as a
 * data operand of trapped SIO instructions.
 *
 * Main code (SYSTEM mode) installs the ISR, enables VBlank IRQs, sets
 * LR_usr = 0xCAFEBABE and idles. The ISR (IRQ mode, called by the BIOS IRQ
 * dispatcher with LR_irq = return address into the BIOS) saves LR_irq,
 * acknowledges the IRQ, then executes trapped accesses to SIODATA32:
 *   str r5, [r4]     (plain trapped store, value 0x12345678)
 *   ldr lr, [r4]     (trapped load into r14: must hit LR_irq)
 *   str lr, [r4]     (trapped store of r14: must read LR_irq)
 *   ldr lr, [r4]     (trapped load into r14 again)
 * and writes observations to IWRAM:
 *   0x03000000: entry LR_irq (BIOS return address)
 *   0x03000004: value loaded into r14 by the first `ldr lr`
 *   0x03000008: r14 value before the `str lr` (0xA1B2C3D4)
 *   0x0300000C: value loaded into r14 by the second `ldr lr`
 * Finally it restores LR_irq and returns with `bx lr` to the BIOS.
 */
	.syntax unified
	.arm
	.global _start
	.text
_start:
	ldr	r0, =0x03007FFC
	ldr	r1, =isr
	str	r1, [r0]
	ldr	r0, =0x04000004
	mov	r1, #8
	strh	r1, [r0]
	ldr	r0, =0x04000200
	mov	r1, #1
	strh	r1, [r0]
	ldr	r0, =0x04000208
	mov	r1, #1
	strh	r1, [r0]
	ldr	lr, =0xCAFEBABE
loop:
	b	loop

isr:
	ldr	r0, =0x03000000
	str	lr, [r0]
	ldr	r2, =0x04000202
	mov	r3, #1
	strh	r3, [r2]
	ldr	r6, =0x03000000
	ldr	r4, =0x04000120
	ldr	r5, =0x12345678
	str	r5, [r4]
	ldr	lr, [r4]
	str	lr, [r6, #4]
	ldr	r5, =0xA1B2C3D4
	mov	lr, r5
	str	lr, [r4]
	str	lr, [r6, #8]
	ldr	lr, [r4]
	str	lr, [r6, #12]
	ldr	lr, [r0]
	bx	lr
	.ltorg
