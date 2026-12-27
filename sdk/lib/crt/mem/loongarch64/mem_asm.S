/*
 * PROJECT:     LiberNT CRT
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Naturally-aligned 64-bit memcpy, memmove, and memset for LoongArch64
 * COPYRIGHT:   Copyright 2026 Chenghao Liu <linkmecry@gmail.com>
 */

    .text
    .balign 16

    .global memcpy
    .global memmove
    .global memset

memcpy:
memmove:
    move    $a3, $a0
    beqz    $a2, .Lcpy_ret
    beq     $a0, $a1, .Lcpy_ret

    bltu    $a0, $a1, .Lcpy_fwd
    sub.d   $t0, $a0, $a1
    bltu    $t0, $a2, .Lcpy_bwd

.Lcpy_fwd:
    li.d    $t8, -1
    bgeu    $a0, $a1, .Lcpy_fwd_chk_align
    sub.d   $t8, $a1, $a0

.Lcpy_fwd_chk_align:
    xor     $t0, $a0, $a1
    andi    $t0, $t0, 7
    bnez    $t0, .Lcpy_fwd_shift

    andi    $t1, $a0, 7
    beqz    $t1, .Lcpy_fwd_a8
    li.d    $t2, 8
    sub.d   $t1, $t2, $t1
    bltu    $a2, $t1, .Lcpy_fwd_bytes
.Lcpy_fwd_align_loop:
    ld.bu   $t0, $a1, 0
    st.b    $t0, $a0, 0
    addi.d  $a1, $a1, 1
    addi.d  $a0, $a0, 1
    addi.d  $a2, $a2, -1
    addi.d  $t1, $t1, -1
    bnez    $t1, .Lcpy_fwd_align_loop

.Lcpy_fwd_a8:
    li.d    $t0, 64
    bltu    $t8, $t0, .Lcpy_fwd_a8_small
    bltu    $a2, $t0, .Lcpy_fwd_a8_small
.Lcpy_fwd_a8_64:
    ld.d    $t0, $a1, 0
    ld.d    $t1, $a1, 8
    ld.d    $t2, $a1, 16
    ld.d    $t3, $a1, 24
    ld.d    $t4, $a1, 32
    ld.d    $t5, $a1, 40
    ld.d    $t6, $a1, 48
    ld.d    $t7, $a1, 56
    st.d    $t0, $a0, 0
    st.d    $t1, $a0, 8
    st.d    $t2, $a0, 16
    st.d    $t3, $a0, 24
    st.d    $t4, $a0, 32
    st.d    $t5, $a0, 40
    st.d    $t6, $a0, 48
    st.d    $t7, $a0, 56
    addi.d  $a1, $a1, 64
    addi.d  $a0, $a0, 64
    addi.d  $a2, $a2, -64
    li.d    $t0, 64
    bgeu    $a2, $t0, .Lcpy_fwd_a8_64

.Lcpy_fwd_a8_small:
    li.d    $t0, 8
    bltu    $a2, $t0, .Lcpy_fwd_bytes
.Lcpy_fwd_a8_8:
    ld.d    $t1, $a1, 0
    st.d    $t1, $a0, 0
    addi.d  $a1, $a1, 8
    addi.d  $a0, $a0, 8
    addi.d  $a2, $a2, -8
    bgeu    $a2, $t0, .Lcpy_fwd_a8_8

.Lcpy_fwd_bytes:
    beqz    $a2, .Lcpy_ret
.Lcpy_fwd_byte_loop:
    ld.bu   $t0, $a1, 0
    st.b    $t0, $a0, 0
    addi.d  $a1, $a1, 1
    addi.d  $a0, $a0, 1
    addi.d  $a2, $a2, -1
    bnez    $a2, .Lcpy_fwd_byte_loop
    b       .Lcpy_ret

.Lcpy_fwd_shift:
    li.d    $t0, 32
    bltu    $a2, $t0, .Lcpy_fwd_bytes
    bltu    $t8, $t0, .Lcpy_fwd_bytes

    andi    $t1, $a0, 7
    beqz    $t1, .Lcpy_fwd_shift_ready
    li.d    $t2, 8
    sub.d   $t1, $t2, $t1
.Lcpy_fwd_shift_align:
    ld.bu   $t0, $a1, 0
    st.b    $t0, $a0, 0
    addi.d  $a1, $a1, 1
    addi.d  $a0, $a0, 1
    addi.d  $a2, $a2, -1
    addi.d  $t1, $t1, -1
    bnez    $t1, .Lcpy_fwd_shift_align

.Lcpy_fwd_shift_ready:
    andi    $a6, $a1, 7
    slli.d  $a4, $a6, 3
    li.d    $t0, 64
    sub.d   $a5, $t0, $a4

    li.d    $t0, 8
    sub.d   $t0, $t0, $a6
    sub.d   $a7, $a2, $t0
    move    $t1, $zero
    move    $t2, $zero
.Lcpy_fwd_shift_prime:
    ld.bu   $t3, $a1, 0
    sll.d   $t3, $t3, $t2
    or      $t1, $t1, $t3
    addi.d  $a1, $a1, 1
    addi.d  $t2, $t2, 8
    addi.d  $t0, $t0, -1
    bnez    $t0, .Lcpy_fwd_shift_prime

    li.d    $t0, 32
    bltu    $a7, $t0, .Lcpy_fwd_shift_8_chk
.Lcpy_fwd_shift_32:
    ld.d    $t2, $a1, 0
    ld.d    $t3, $a1, 8
    ld.d    $t4, $a1, 16
    ld.d    $t5, $a1, 24

    sll.d   $t6, $t2, $a5
    or      $t6, $t1, $t6
    st.d    $t6, $a0, 0

    srl.d   $t7, $t2, $a4
    sll.d   $t6, $t3, $a5
    or      $t6, $t7, $t6
    st.d    $t6, $a0, 8

    srl.d   $t7, $t3, $a4
    sll.d   $t6, $t4, $a5
    or      $t6, $t7, $t6
    st.d    $t6, $a0, 16

    srl.d   $t7, $t4, $a4
    sll.d   $t6, $t5, $a5
    or      $t6, $t7, $t6
    st.d    $t6, $a0, 24

    srl.d   $t1, $t5, $a4
    addi.d  $a1, $a1, 32
    addi.d  $a0, $a0, 32
    addi.d  $a2, $a2, -32
    addi.d  $a7, $a7, -32
    bgeu    $a7, $t0, .Lcpy_fwd_shift_32

.Lcpy_fwd_shift_8_chk:
    li.d    $t0, 8
    bltu    $a7, $t0, .Lcpy_fwd_shift_tail
.Lcpy_fwd_shift_8:
    ld.d    $t2, $a1, 0
    sll.d   $t6, $t2, $a5
    or      $t6, $t1, $t6
    st.d    $t6, $a0, 0
    srl.d   $t1, $t2, $a4
    addi.d  $a1, $a1, 8
    addi.d  $a0, $a0, 8
    addi.d  $a2, $a2, -8
    addi.d  $a7, $a7, -8
    bgeu    $a7, $t0, .Lcpy_fwd_shift_8

.Lcpy_fwd_shift_tail:
    li.d    $t0, 8
    sub.d   $t0, $t0, $a6
.Lcpy_fwd_shift_drain:
    st.b    $t1, $a0, 0
    srli.d  $t1, $t1, 8
    addi.d  $a0, $a0, 1
    addi.d  $a2, $a2, -1
    addi.d  $t0, $t0, -1
    bnez    $t0, .Lcpy_fwd_shift_drain
    b       .Lcpy_fwd_bytes

.Lcpy_bwd:
    sub.d   $t8, $a0, $a1
    add.d   $a0, $a0, $a2
    add.d   $a1, $a1, $a2

    xor     $t0, $a0, $a1
    andi    $t0, $t0, 7
    bnez    $t0, .Lcpy_bwd_bytes
    li.d    $t0, 8
    bltu    $t8, $t0, .Lcpy_bwd_bytes
    li.d    $t0, 16
    bltu    $a2, $t0, .Lcpy_bwd_bytes

    andi    $t1, $a0, 7
    beqz    $t1, .Lcpy_bwd_a8
.Lcpy_bwd_align_loop:
    addi.d  $a1, $a1, -1
    addi.d  $a0, $a0, -1
    ld.bu   $t0, $a1, 0
    st.b    $t0, $a0, 0
    addi.d  $a2, $a2, -1
    addi.d  $t1, $t1, -1
    bnez    $t1, .Lcpy_bwd_align_loop

.Lcpy_bwd_a8:
    li.d    $t0, 8
    bltu    $a2, $t0, .Lcpy_bwd_bytes
.Lcpy_bwd_a8_8:
    addi.d  $a1, $a1, -8
    addi.d  $a0, $a0, -8
    ld.d    $t1, $a1, 0
    st.d    $t1, $a0, 0
    addi.d  $a2, $a2, -8
    bgeu    $a2, $t0, .Lcpy_bwd_a8_8

.Lcpy_bwd_bytes:
    beqz    $a2, .Lcpy_ret
.Lcpy_bwd_byte_loop:
    addi.d  $a1, $a1, -1
    addi.d  $a0, $a0, -1
    ld.bu   $t0, $a1, 0
    st.b    $t0, $a0, 0
    addi.d  $a2, $a2, -1
    bnez    $a2, .Lcpy_bwd_byte_loop

.Lcpy_ret:
    move    $a0, $a3
    jr      $ra

    .balign 16
memset:
    move    $a3, $a0
    beqz    $a2, .Lset_ret

    andi    $a1, $a1, 0xff
    li.d    $t0, 16
    bltu    $a2, $t0, .Lset_bytes

    slli.d  $t1, $a1, 8
    or      $t1, $t1, $a1
    slli.d  $t2, $t1, 16
    or      $t1, $t1, $t2
    slli.d  $t2, $t1, 32
    or      $t1, $t1, $t2

    andi    $t2, $a0, 7
    beqz    $t2, .Lset_a8
    li.d    $t3, 8
    sub.d   $t2, $t3, $t2
.Lset_align_loop:
    st.b    $a1, $a0, 0
    addi.d  $a0, $a0, 1
    addi.d  $a2, $a2, -1
    addi.d  $t2, $t2, -1
    bnez    $t2, .Lset_align_loop

.Lset_a8:
    li.d    $t0, 64
    bltu    $a2, $t0, .Lset_a8_small
.Lset_a8_64:
    st.d    $t1, $a0, 0
    st.d    $t1, $a0, 8
    st.d    $t1, $a0, 16
    st.d    $t1, $a0, 24
    st.d    $t1, $a0, 32
    st.d    $t1, $a0, 40
    st.d    $t1, $a0, 48
    st.d    $t1, $a0, 56
    addi.d  $a0, $a0, 64
    addi.d  $a2, $a2, -64
    bgeu    $a2, $t0, .Lset_a8_64

.Lset_a8_small:
    li.d    $t0, 8
    bltu    $a2, $t0, .Lset_bytes
.Lset_a8_8:
    st.d    $t1, $a0, 0
    addi.d  $a0, $a0, 8
    addi.d  $a2, $a2, -8
    bgeu    $a2, $t0, .Lset_a8_8

.Lset_bytes:
    beqz    $a2, .Lset_ret
.Lset_byte_loop:
    st.b    $a1, $a0, 0
    addi.d  $a0, $a0, 1
    addi.d  $a2, $a2, -1
    bnez    $a2, .Lset_byte_loop

.Lset_ret:
    move    $a0, $a3
    jr      $ra
