; Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
; AES-128-XTS (IEEE 1619; dm-crypt aes-xts-plain64, 512-byte sectors) with AES-NI.
; In the hypervisor the guest's XMM registers are still live after a #VMEXIT,
; so the ones used here are saved and restored.
;
; keys (16-byte aligned): +0 encryption round keys (11 x 16) of the data key,
; +176 its decryption round keys, +352 encryption round keys of the tweak key.

bits 64
default rel
section .text
global aes_prepare, aes_xts_sectors

; aes_prepare(keys): the decryption round keys from the encryption ones
aes_prepare:
    sub     rsp, 16
    movdqu  [rsp], xmm0
    movdqa  xmm0, [rdi + 160]
    movdqa  [rdi + 176], xmm0
%assign i 1
%rep 9
    aesimc  xmm0, [rdi + 160 - 16 * i]
    movdqa  [rdi + 176 + 16 * i], xmm0
%assign i i + 1
%endrep
    movdqa  xmm0, [rdi]
    movdqa  [rdi + 176 + 160], xmm0
    movdqu  xmm0, [rsp]
    add     rsp, 16
    ret

; aes_xts_sectors(buf, count, sector, keys, enc): count 512-byte sectors in
; place; the first one's tweak is sector (64-bit, little endian)
aes_xts_sectors:
    sub     rsp, 32
    movdqu  [rsp], xmm0
    movdqu  [rsp + 16], xmm1
.sector:
    test    rsi, rsi
    jz      .out
    movq    xmm1, rdx
    pxor    xmm1, [rcx + 352]
%assign i 1
%rep 9
    aesenc  xmm1, [rcx + 352 + 16 * i]
%assign i i + 1
%endrep
    aesenclast xmm1, [rcx + 352 + 160]
    mov     r9d, 32
.block:
    movdqu  xmm0, [rdi]
    pxor    xmm0, xmm1
    test    r8d, r8d
    jz      .dec
    pxor    xmm0, [rcx]
%assign i 1
%rep 9
    aesenc  xmm0, [rcx + 16 * i]
%assign i i + 1
%endrep
    aesenclast xmm0, [rcx + 160]
    jmp     .mix
.dec:
    pxor    xmm0, [rcx + 176]
%assign i 1
%rep 9
    aesdec  xmm0, [rcx + 176 + 16 * i]
%assign i i + 1
%endrep
    aesdeclast xmm0, [rcx + 176 + 160]
.mix:
    pxor    xmm0, xmm1
    movdqu  [rdi], xmm0
    movq    rax, xmm1               ; tweak times x in GF(2^128)
    pextrq  r10, xmm1, 1
    mov     r11, r10
    sar     r11, 63
    and     r11d, 0x87
    shld    r10, rax, 1
    shl     rax, 1
    xor     rax, r11
    movq    xmm1, rax
    pinsrq  xmm1, r10, 1
    add     rdi, 16
    dec     r9d
    jnz     .block
    inc     rdx
    dec     rsi
    jmp     .sector
.out:
    movdqu  xmm0, [rsp]
    movdqu  xmm1, [rsp + 16]
    add     rsp, 32
    ret
