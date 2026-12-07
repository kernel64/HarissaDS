@ HarissaDS - built-in replacement ARM7 BIOS (16 KB at 0), for playing
@ without BIOS dumps (direct boot only). Written from GBATEK: "BIOS
@ Functions", "BIOS RAM Usage", "DS Interrupts". GPL-2.0-only.
@ Assembled by tools/gen_hle_bios.py into core/ds/hds_hle_bios_img.cpp.
@ (30h..1077h, where the real BIOS keeps its cartridge KEY1 table, stay
@ zero: the built-in BIOS only boots decrypted cartridge dumps directly.)

        .arch   armv4t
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

        .org    0x1080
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

@ Exceptions other than IRQ / SWI go to the debug handler at [380FFDCh]
@ (GBATEK "BIOS RAM Usage": NDS7 debug stack top / vector); none set: the
@ CPU stays here.
debug_exc:
        ldr     sp, =0x0380FFDC
        stmdb   sp!, {r12, lr}
        ldr     r12, [sp, #8]
        cmp     r12, #0
        beq     .
        mov     lr, pc
        bx      r12
        b       .

@ IRQ: the user handler at [380FFFCh], read through its mirror 3FFFFFCh
irq_entry:
        stmdb   sp!, {r0-r3, r12, lr}
        mov     r0, #0x04000000
        add     lr, pc, #0
        ldr     pc, [r0, #-4]
        ldmia   sp!, {r0-r3, r12, lr}
        subs    pc, lr, #4

swi_entry:
        SWI_DISPATCH swi_table, swi_bad
        .word   swi_c00, swi_bad, swi_bad, swi_wait_by_loop         @ 00 SoftReset .. 03 WaitByLoop
        .word   swi_intr_wait, swi_vblank_intr_wait, swi_halt, swi_sleep @ 04 .. 07 Sleep
        .word   swi_sound_bias, swi_c09, swi_bad, swi_c0b           @ 08 SoundBias, 09 Div, 0A, 0B CpuSet
        .word   swi_c0c, swi_c0d, swi_c0e, swi_c0f                  @ CpuFastSet, Sqrt, GetCRC16, IsDebugger
        .word   swi_c10, swi_c11, swi_lz77_cb16, swi_huff_cb        @ BitUnPack, LZ77 8-bit, LZ77 callback, Huffman
        .word   swi_c14, swi_rl_cb16, swi_bad, swi_bad              @ RL 8-bit, RL callback, 16, 17
        .word   swi_bad, swi_bad, swi_c1a, swi_c1b                  @ 18, 19, GetSineTable, GetPitchTable
        .word   swi_c1c, swi_c1d, swi_bad, swi_custom_halt          @ GetVolumeTable, GetBootProcs, 1E, 1F CustomHalt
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
swi_c1a: CFUNC 0x1A
swi_c1b: CFUNC 0x1B
swi_c1c: CFUNC 0x1C
swi_c1d: CFUNC 0x1D

        WAIT_BY_LOOP

@ Halt (06h), Sleep (07h), CustomHalt (1Fh, r2): a write to HALTCNT
@ (r11 / r12 are restored by the SWI return)
swi_halt:
        mov     r2, #0x80
swi_custom_halt:
        mov     r12, #0x04000000
        strb    r2, [r12, #0x301]
        bx      lr
swi_sleep:
        mov     r2, #0xC0
        b       swi_custom_halt

@ VBlankIntrWait (05h): IntrWait with r0 = 1, r1 = 1
swi_vblank_intr_wait:
        mov     r0, #1
        mov     r1, #1
@ IntrWait (04h): r0 = 1 discards the old flags of r1 first; sets IME = 1,
@ returns as soon as one of r1's flags is set in the check word at
@ [380FFF8h] (the user IRQ handler sets it), clearing them; halts between
@ checks.
swi_intr_wait:
        stmdb   sp!, {r4, lr}
        ldr     r4, =0x0380FFF8
        mov     r12, #0x04000000
        mov     r3, #0
        str     r3, [r12, #0x208]
        cmp     r0, #0
        ldrne   r3, [r4]
        bicne   r3, r3, r1
        strne   r3, [r4]
        b       2f
1:      mov     r3, #0x80
        strb    r3, [r12, #0x301]
        mov     r3, #0
        str     r3, [r12, #0x208]
2:      ldr     r3, [r4]
        ands    r0, r3, r1
        bicne   r3, r3, r1
        strne   r3, [r4]
        mov     r3, #1
        str     r3, [r12, #0x208]
        beq     1b
        ldmia   sp!, {r4, lr}
        bx      lr

@ SoundBias (08h): SOUNDBIAS level one step at a time towards 0 (r0 = 0)
@ or 200h, with a WaitByLoop-style delay of r1 between steps
swi_sound_bias:
        ldr     r12, =0x04000504
        cmp     r0, #0
        movne   r0, #0x200
1:      ldrh    r2, [r12]
        lsl     r3, r2, #22
        lsr     r3, r3, #22
        cmp     r3, r0
        bxeq    lr
        addlo   r2, r2, #1
        subhi   r2, r2, #1
        strh    r2, [r12]
        mov     r3, r1
2:      subs    r3, r3, #1
        bgt     2b
        b       1b

        .include "decomp.inc"

        .ltorg
        .org    0x4000
