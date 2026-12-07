@ HarissaDS - built-in replacement ARM9 BIOS (4 KB at FFFF0000h), for playing
@ without BIOS dumps (direct boot only). Written from GBATEK: "BIOS
@ Functions", "BIOS RAM Usage", "DS Interrupts". GPL-2.0-only.
@ Assembled by tools/gen_hle_bios.py into core/ds/hds_hle_bios_img.cpp.

        .arch   armv5te
        .arm
        .include "common.inc"

        .text
        .org    0x00
        b       vec_reset
        b       vec_undef
        b       swi_entry
        b       vec_pabt
        b       vec_dabt
        b       vec_resv
        b       irq_entry
        b       vec_fiq

@ 20h..BBh: the Nintendo logo (the boot code copies it from the cartridge
@ header, as games may compare it with a GBA cartridge's)
        .org    0x20
        .space  0x9C, 0

        .org    0xC0
vec_reset:
        TRAP    HLE_RESET
        b       .

vec_undef:
        TRAP    HLE_EXC + 1
        b       debug_exc
vec_pabt:
        TRAP    HLE_EXC + 3
        b       debug_exc
vec_dabt:
        TRAP    HLE_EXC + 4
        b       debug_exc
vec_resv:
        TRAP    HLE_EXC + 5
        b       debug_exc
vec_fiq:
        TRAP    HLE_EXC + 7
        b       debug_exc

@ Exceptions other than IRQ / SWI go to the debug handler at [27FFD9Ch]
@ (GBATEK "BIOS RAM Usage": NDS9 debug vector, its stack below it); none
@ set: the CPU stays here.
debug_exc:
        ldr     sp, =0x027FFD9C
        stmdb   sp!, {r12, lr}
        ldr     r12, [sp, #8]
        cmp     r12, #0
        beq     .
        blx     r12
        b       .

@ IRQ: the user handler at [DTCM + 3FFCh] (DTCM base from CP15)
irq_entry:
        stmdb   sp!, {r0-r3, r12, lr}
        mrc     p15, 0, r0, c9, c1, 0
        lsr     r0, r0, #12
        lsl     r0, r0, #12
        add     r0, r0, #0x4000
        mov     lr, pc
        ldr     pc, [r0, #-4]
        ldmia   sp!, {r0-r3, r12, lr}
        subs    pc, lr, #4

swi_entry:
        SWI_DISPATCH swi_table, swi_bad
        .word   swi_c00, swi_bad, swi_bad, swi_wait_by_loop         @ 00 SoftReset .. 03 WaitByLoop
        .word   swi_intr_wait, swi_vblank_intr_wait, swi_halt, swi_bad   @ 04 .. 07
        .word   swi_bad, swi_c09, swi_bad, swi_c0b                  @ 08, 09 Div, 0A, 0B CpuSet
        .word   swi_c0c, swi_c0d, swi_c0e, swi_c0f                  @ CpuFastSet, Sqrt, GetCRC16, IsDebugger
        .word   swi_c10, swi_c11, swi_lz77_cb16, swi_huff_cb        @ BitUnPack, LZ77 8-bit, LZ77 callback, Huffman
        .word   swi_c14, swi_rl_cb16, swi_c16, swi_bad              @ RL 8-bit, RL callback, Diff8bit, 17
        .word   swi_c18, swi_bad, swi_bad, swi_bad                  @ Diff16bit, 19..1B
        .word   swi_bad, swi_bad, swi_bad, swi_custom_post          @ 1C..1E, 1F CustomPost
        SWI_RETURN

swi_bad:
        TRAP    HLE_BADSWI
        bx      lr

swi_c00: CFUNC 0x00
swi_c09: CFUNC 0x09
swi_c0b: CFUNC 0x0B
swi_c0c: CFUNC 0x0C
swi_c0d: CFUNC 0x0D
swi_c0e: CFUNC 0x0E
swi_c0f: CFUNC 0x0F
swi_c10: CFUNC 0x10
swi_c11: CFUNC 0x11
swi_c14: CFUNC 0x14
swi_c16: CFUNC 0x16
swi_c18: CFUNC 0x18

        WAIT_BY_LOOP

@ Halt (06h): CP15 wait for interrupt; destroys r0 as the real one
swi_halt:
        mov     r0, #0
        mcr     p15, 0, r0, c7, c0, 4
        bx      lr

@ VBlankIntrWait (05h): IntrWait with r0 = 1, r1 = 1
swi_vblank_intr_wait:
        mov     r0, #1
        mov     r1, #1
@ IntrWait (04h): r0 = 1 discards the old flags of r1 first; sets IME = 1,
@ then halts until one of r1's flags is set in the check word at
@ [DTCM + 3FF8h] (the user IRQ handler sets it), clears them and returns.
@ As GBATEK documents for the NDS9, it always waits for one IRQ first, even
@ when a wanted flag is already set (r0 = 0 does not return at once).
swi_intr_wait:
        stmdb   sp!, {r4, lr}
        mrc     p15, 0, r4, c9, c1, 0
        lsr     r4, r4, #12
        lsl     r4, r4, #12
        add     r4, r4, #0x4000
        sub     r4, r4, #8
        mov     r12, #0x04000000
        cmp     r0, #0
        beq     2f
        mov     r3, #0
        str     r3, [r12, #0x208]
        ldr     r3, [r4]
        bic     r3, r3, r1
        str     r3, [r4]
2:      mov     r3, #1
        str     r3, [r12, #0x208]
1:      mov     r0, #0
        mcr     p15, 0, r0, c7, c0, 4
        mov     r3, #0
        str     r3, [r12, #0x208]
        ldr     r3, [r4]
        ands    r0, r3, r1
        bicne   r3, r3, r1
        strne   r3, [r4]
        mov     r3, #1
        str     r3, [r12, #0x208]
        beq     1b
        ldmia   sp!, {r4, lr}
        bx      lr

@ CustomPost (1Fh): r0 to POSTFLG
swi_custom_post:
        mov     r12, #0x04000000
        str     r0, [r12, #0x300]
        bx      lr

        .include "decomp.inc"

        .ltorg
        .org    0x1000
