@ HarissaDS - built-in BIOS: the "ReadByCallback" decompression functions
@ (SWI 12h LZ77, 13h Huffman, 15h run-length), shared by both CPUs. In
@ assembly because they call the game's callback functions (GBATEK "BIOS
@ Decompression Functions", "NDS/DSi Decompression Callbacks"): the
@ structure at r3 holds Open (r0 = source, r1 = destination, r2 = the user
@ parameter; returns the header or a negative error), Close (optional),
@ Get_8bit, Get_16bit (unused), Get_32bit (Huffman); ARM or THUMB (bit 0).
@ Each gets the current source address in r0. The SWI returns the
@ decompressed size, or the negative code of Open / Close.
@
@ Registers kept across the callbacks (r4-r11, as the ARM calling
@ convention preserves them): r4 source, r5 destination, r6 structure,
@ r7 bytes left, r11 the result.

@ calls the callback at offset `off` of the structure
        .macro CALLBACK off
        ldr     r12, [r6, #\off]
        mov     lr, pc
        bx      r12
        .endm

@ r0 = next source byte
        .macro GET8
        mov     r0, r4
        CALLBACK 8
        add     r4, r4, #1
        and     r0, r0, #0xFF
        .endm

@ writes byte r0 in 16-bit units (r9 holds the pending even byte); r7 -= 1
        .macro PUT16
        tst     r5, #1
        orrne   r9, r9, r0, lsl #8
        strhne  r9, [r5, #-1]
        moveq   r9, r0
        add     r5, r5, #1
        sub     r7, r7, #1
        .endm

@ the start shared by the three: Open, then r7 = r11 = size; branches to
@ cb_out with an error code
        .macro CB_OPEN
        stmdb   sp!, {r4-r11, lr}
        mov     r4, r0
        mov     r5, r1
        mov     r6, r3
        CALLBACK 0
        cmp     r0, #0
        blt     cb_out
        add     r4, r4, #4
        lsr     r7, r0, #8
        mov     r11, r7
        .endm

@ ---- SWI 12h: LZ77UnCompReadByCallbackWrite16bit ----
@ (16-bit writes: a copy from [dest-1] reads the halfword in memory, so
@ disp 0 does not work, as on the real BIOS)
swi_lz77_cb16:
        CB_OPEN
lz_flags:
        cmp     r7, #0
        ble     cb_close
        GET8
        lsl     r10, r0, #24
        mov     r8, #8
lz_block:
        cmp     r7, #0
        ble     cb_close
        subs    r8, r8, #1
        bmi     lz_flags
        lsls    r10, r10, #1
        bcs     lz_copy
        GET8
        PUT16
        b       lz_block
lz_copy:
        GET8
        stmdb   sp!, {r0}
        GET8
        ldmia   sp!, {r1}
        and     r2, r1, #15
        orr     r2, r0, r2, lsl #8
        add     r2, r2, #1              @ displacement
        lsr     r3, r1, #4
        add     r3, r3, #3              @ length
lz_rep:
        sub     r1, r5, r2
        bic     r0, r1, #1
        ldrh    r0, [r0]
        tst     r1, #1
        lsrne   r0, r0, #8
        and     r0, r0, #0xFF
        PUT16
        cmp     r7, #0
        ble     cb_close
        subs    r3, r3, #1
        bgt     lz_rep
        b       lz_block

@ ---- SWI 15h: RLUnCompReadByCallbackWrite16bit ----
swi_rl_cb16:
        CB_OPEN
rl_next:
        cmp     r7, #0
        ble     cb_close
        GET8
        tst     r0, #0x80
        and     r8, r0, #0x7F
        bne     rl_run
        add     r8, r8, #1
rl_lit:
        GET8
        PUT16
        cmp     r7, #0
        ble     cb_close
        subs    r8, r8, #1
        bgt     rl_lit
        b       rl_next
rl_run:
        add     r8, r8, #3
        GET8
        mov     r10, r0
rl_rep:
        mov     r0, r10
        PUT16
        cmp     r7, #0
        ble     cb_close
        subs    r8, r8, #1
        bgt     rl_rep
        b       rl_next

@ Close (if any) and the result
cb_close:
        ldr     r12, [r6, #4]
        cmp     r12, #0
        beq     1f
        mov     r0, r4
        mov     lr, pc
        bx      r12
        cmp     r0, #0
        blt     cb_out
1:      mov     r0, r11
cb_out:
        ldmia   sp!, {r4-r11, lr}
        bx      lr

@ ---- SWI 13h: HuffUnCompReadByCallback ----
@ r2 = a temp buffer for the tree (up to 200h bytes). Output in 32-bit units.
@ Frame: [sp] buffer, [sp+4] data size in bits, [sp+8] total, [sp+12]
@ bit position in the output word. r8 bitstream word, r9 its bits left,
@ r10 current node, r11 output word.
swi_huff_cb:
        stmdb   sp!, {r4-r11, lr}
        sub     sp, sp, #16
        str     r2, [sp]
        mov     r4, r0
        mov     r5, r1
        mov     r6, r3
        CALLBACK 0
        cmp     r0, #0
        blt     huff_out
        add     r4, r4, #4
        lsr     r7, r0, #8
        str     r7, [sp, #8]
        ands    r1, r0, #15
        moveq   r1, #8                  @ (0 would never fill a word)
        str     r1, [sp, #4]
        GET8                            @ tree size / 2 - 1
        ldr     r1, [sp]
        strb    r0, [r1]
        add     r10, r0, #1
        lsl     r10, r10, #1            @ tree bytes, the size byte included
        mov     r9, #1
huff_tree:
        cmp     r9, r10
        bge     huff_go
        GET8
        ldr     r1, [sp]
        strb    r0, [r1, r9]
        add     r9, r9, #1
        b       huff_tree
huff_go:
        mov     r9, #0
        mov     r11, #0
        str     r11, [sp, #12]
        ldr     r10, [sp]
        add     r10, r10, #1            @ root node
huff_bit:
        cmp     r7, #0
        ble     huff_done
        subs    r9, r9, #1
        bpl     1f
        mov     r0, r4
        CALLBACK 16
        add     r4, r4, #4
        mov     r8, r0
        mov     r9, #31
1:      ldrb    r0, [r10]
        bic     r1, r10, #1
        and     r2, r0, #0x3F
        add     r1, r1, r2, lsl #1
        add     r1, r1, #2              @ child 0
        lsls    r8, r8, #1              @ C = the next bit (bit 31 first)
        addcs   r1, r1, #1
        movcs   r2, #0x40
        movcc   r2, #0x80
        tst     r0, r2
        moveq   r10, r1
        beq     huff_bit
        ldrb    r0, [r1]                @ a data node
        ldr     r3, [sp, #12]
        orr     r11, r11, r0, lsl r3
        ldr     r2, [sp, #4]
        add     r3, r3, r2
        ldr     r10, [sp]
        add     r10, r10, #1
        cmp     r3, #32
        strlo   r3, [sp, #12]
        blo     huff_bit
        str     r11, [r5], #4
        mov     r11, #0
        str     r11, [sp, #12]
        sub     r7, r7, #4
        b       huff_bit
huff_done:
        ldr     r11, [sp, #8]
        add     sp, sp, #16
        b       cb_close
huff_out:
        add     sp, sp, #16
        b       cb_out
