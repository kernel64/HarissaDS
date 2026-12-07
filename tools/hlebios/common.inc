@ HarissaDS - built-in replacement BIOS, parts shared by the ARM9 and ARM7
@ images. Written from GBATEK ("BIOS Functions", "BIOS RAM Usage"); no code
@ from any BIOS dump or other replacement BIOS. GPL-2.0-only.
@
@ The SWI functions that are plain computation or memory work run in C++
@ (core/ds/hds_hle_bios.cpp): their entry is an HLE trap, an instruction of
@ the permanently undefined space (E7F000F0h | imm12 << 8 | imm4) that the
@ CPU hands to the C++ handler when it executes inside this BIOS.

        .syntax unified

@ HLE trap: the C++ handler runs service `n` (0..FFFFh)
        .macro TRAP n
        .word 0xE7F000F0 | ((((\n) >> 4) & 0xFFF) << 8) | ((\n) & 15)
        .endm

@ Trap services besides the SWI numbers 00h..1Fh
        .equ HLE_RESET, 0x100       @ the reset vector was reached
        .equ HLE_BADSWI, 0x101      @ an SWI number without a function (r12)
        .equ HLE_EXC, 0x110         @ + vector / 4: undefined / abort / FIQ entry

@ An SWI function done in C++: the trap, then back to the dispatcher
        .macro CFUNC n
        TRAP \n
        bx lr
        .endm

@ SWI entry. As GBATEK describes the real one ("How BIOS Processes SWIs"):
@ SPSR, r11, r12 and r14 on the supervisor stack, then system mode with the
@ caller's IRQ disable bit, so that the function uses the caller's stack and
@ IRQs are taken while it waits. ARM state: comment field bits 16-23; THUMB:
@ the low byte of the instruction.
        .macro SWI_DISPATCH table_label, bad_label
        stmdb   sp!, {r11, r12, lr}
        mrs     r11, spsr
        tst     r11, #0x20
        ldrhne  r12, [lr, #-2]
        ldreq   r12, [lr, #-4]
        lsreq   r12, r12, #16
        and     r12, r12, #0xFF
        stmdb   sp!, {r11}
        and     r11, r11, #0x80
        orr     r11, r11, #0x1F
        msr     cpsr_fc, r11
        stmdb   sp!, {r2, lr}
        adr     lr, swi_return
        cmp     r12, #0x20
        ldrlo   pc, [pc, r12, lsl #2]
        b       \bad_label
\table_label:
        .endm

        .macro SWI_RETURN
swi_return:
        ldmia   sp!, {r2, lr}
        mov     r12, #0xD3
        msr     cpsr_fc, r12
        ldmia   sp!, {r11}
        msr     spsr_fc, r11
        ldmia   sp!, {r11, r12, lr}
        movs    pc, lr
        .endm

@ WaitByLoop (SWI 03h): "LOP: SUB R0,1 / BGT LOP" in THUMB code, as GBATEK
@ says the NDS BIOS does it
        .macro WAIT_BY_LOOP
swi_wait_by_loop:
        add     r12, pc, #1
        bx      r12
        .thumb
1:      subs    r0, #1
        bgt     1b
        bx      lr
        .arm
        .align  2
        .endm
