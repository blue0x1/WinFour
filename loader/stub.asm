; Copyright (C) 2026 Chokri Hammedi (blue0x1) <https://github.com/blue0x1>
; PS4 -> UEFI handoff stub.
; Linux kexec (crash path, so amdgpu never shuts the screen off) jumps here in
; 64-bit mode. The stub:
;   - loads its own GDT and identity page tables (0-64 GB, 1 GB pages)
;   - points CRTC0 at a linear 1920x1080 buffer in VRAM and fills it
;   - fixes the ACPI MADT: only this CPU, plus an I/O APIC entry
;   - starts UEFI (Universal Payload entry, HOB list in RCX) as the guest of a
;     thin AMD-V hypervisor (hv.c) that gives Windows what the PS4 lacks:
;     PM timer, CMOS RTC with its periodic interrupt, an I/O APIC.
;     The stub's 1 MB is reserved memory, so it stays.
; ps4-uefi-boot fills the parameter block. Position independent.

bits 64
default rel

global start, hv_resume, hv_enter, hv_nmi_entry, hv_gp_entry, hv_fault_entry
global msr_probe, msr_fault, guest_idtr, vmcb, hsave, msrpm, iopm, gdt, tss
global hv_ap_entry, hv_ap_go, tramp_start, tramp_end, t_32, t_64, t_gdt, t_gdtr, t_ptr32, t_ptr64, t_cr3, t_stack, t_entry, t_prog
extern hv_setup, hv_exit, hv_acpi, hv_host_fault, hv_ap_main, pcpu_raw

section .text

FB_GPU     equ 0xF01000000          ; VRAM + 16 MB as the GPU sees it
FB_CPU     equ 0xE1000000           ; the same through the VRAM BAR
DCE        equ 0xE4800000           ; GPU registers (BAR 2)
GRPH_ENABLE    equ 0x1a00*4
GRPH_CONTROL   equ 0x1a01*4
GRPH_ADDR      equ 0x1a04*4         ; primary surface address
GRPH_PITCH     equ 0x1a06*4
GRPH_ADDR_HIGH equ 0x1a07*4
LAPIC      equ 0xFEE00000

TSC_HZ     equ 1593917440           ; PS4 TSC
PM_HZ      equ 3579545              ; ACPI PM timer
PM_PORT    equ 0x1008

; VMCB offsets (AMD APM vol. 2, appendix B)
V_INTERCEPT_MISC1 equ 0x00C
V_INTERCEPT_MISC2 equ 0x010
V_IOPM        equ 0x040
V_MSRPM       equ 0x048
V_ASID        equ 0x058
V_TLB_CTL     equ 0x05C
V_EXITCODE    equ 0x070
V_EXITINFO1   equ 0x078
V_EXITINFO2   equ 0x080
V_EVENTINJ    equ 0x0A8
V_NRIP        equ 0x0C8
S_ES          equ 0x400
S_CS          equ 0x410
S_SS          equ 0x420
S_DS          equ 0x430
S_FS          equ 0x440
S_GS          equ 0x450
S_GDTR        equ 0x460
S_IDTR        equ 0x480
S_TR          equ 0x490
S_CPL         equ 0x4CB
S_EFER        equ 0x4D0
S_CR4         equ 0x548
S_CR3         equ 0x550
S_CR0         equ 0x558
S_DR7         equ 0x560
S_DR6         equ 0x568
S_RFLAGS      equ 0x570
S_RIP         equ 0x578
S_RSP         equ 0x5D8
S_RAX         equ 0x5F8
S_GPAT        equ 0x668

start:
    jmp     real_start
    align   8
params:
hob_list:   dq 0                    ; +8  set by ps4-uefi-boot
upl_entry:  dq 0                    ; +16
fill:       dq 0x00182848           ; +24 stub-reached colour
copy_list:  dq 0                    ; +32 {src, dst, len} runs: the RAM disk, gathered
copy_count: dq 0                    ; +40 from the pages Linux held it in
rtc_time:   db 0, 0, 0x12, 1, 1, 0x26, 0x20, 1   ; +48 sec min hour day month year century weekday (BCD)
tsc_hz:     dq 0                    ; +56 0 = the PS4's
hv_flags:   dq 0                    ; +64 hv.c F_* (0 on the PS4: performance counter NMI timer on)
enter_off:  dq hv_enter - start     ; +72 for tests that call hv_enter themselves
stats_off:  dq 0                    ; +80 set by hv.c
rsdp_addr:  dq 0                    ; +88 0 = search the BIOS area
vd_cfg:     dq 0                    ; +96 virtual disks (vdisk.h), set by ps4-uefi-boot
vd_dma:     dq 0                    ; +104 1 MB for the hypervisor's own drive DMA
wifi_cfg:   times 128 db 0          ; +112 v43 WiFi name and password

real_start:
    cli
    cld
    lea     rsp, [stack_top]

    ; GDT: null, 64-bit code (0x08), data (0x10)
    lea     rax, [gdt]
    mov     [gdtr + 2], rax
    lgdt    [gdtr]
    push    0x08
    lea     rax, [.cs]
    push    rax
    retfq
.cs:
    mov     ax, 0x10
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     fs, ax
    mov     gs, ax

    ; identity map 0-64 GB with 1 GB pages
    lea     rdi, [pdpt]
    xor     rcx, rcx
.map:
    mov     rax, rcx
    shl     rax, 30
    or      rax, 0x83               ; present, writable, 1 GB page
    mov     [rdi + rcx*8], rax
    inc     rcx
    cmp     rcx, 64
    jb      .map
    lea     rax, [pdpt]
    or      rax, 0x03
    lea     rdi, [pml4]
    mov     [rdi], rax
    mov     cr3, rdi

    ; gather the RAM disk (none of its source pages lie inside its destination)
    mov     r8, [copy_list]
    mov     rbx, [copy_count]
    test    rbx, rbx
    jz      .copied
.copy:
    mov     rsi, [r8]
    mov     rdi, [r8 + 8]
    mov     rcx, [r8 + 16]
    shr     rcx, 3
    rep     movsq
    add     r8, 24
    dec     rbx
    jnz     .copy
.copied:

    ; local APIC on (crash shutdown turned it off)
    mov     ecx, 0x1b
    rdmsr
    or      eax, 0x800
    wrmsr
    mov     rbx, LAPIC + 0xF0
    mov     eax, [rbx]
    or      eax, 0x1ff
    mov     [rbx], eax

    ; screen: CRTC0 -> our linear buffer
    mov     rbx, DCE
    mov     eax, [rbx + GRPH_CONTROL]
    and     eax, ~0x00F00000
    or      eax, 0x00100000         ; ARRAY_MODE 1: linear aligned
    mov     [rbx + GRPH_CONTROL], eax
    mov     dword [rbx + GRPH_PITCH], 1920
    mov     rax, FB_GPU
    mov     rdx, rax
    shr     rdx, 32
    mov     [rbx + GRPH_ADDR_HIGH], edx
    mov     [rbx + GRPH_ADDR], eax
    mov     dword [rbx + GRPH_ENABLE], 1

    mov     rdi, FB_CPU
    mov     eax, [fill]
    mov     ecx, 1920*1080
    rep     stosd
    mov     rbx, FB_CPU + 0x7F0000
    mov     dword [rbx], 0          ; reset the UEFI screen log cursor

    lea     rdi, [start]
    call    hv_acpi                 ; one CPU in the MADT, plus an I/O APIC entry
    lea     rdi, [start]
    call    hv_enter                ; from here on a guest (or plain, without AMD-V)
    jmp     plain

plain:
    ; UEFI Universal Payload: VOID EFIAPI Entry (VOID *HobList)
    mov     rcx, [hob_list]
    mov     rax, [upl_entry]
    and     rsp, -16
    sub     rsp, 32
    call    rax
dead:
    hlt
    jmp     dead

; ---------------------------------------------------------------------------
; mark: a 32x32 square in the top right corner, colour eax, slot ecx (0, 1, ..)
; going left. Clobbers rdi, rdx, rcx.
mark:
    push    rax
    imul    ecx, ecx, 40
    mov     edi, 1920 - 40
    sub     edi, ecx
    shl     edi, 2
    mov     rdx, FB_CPU + 8*1920*4  ; (as an immediate it would sign-extend)
    add     rdi, rdx
    mov     edx, 32
.row:
    mov     ecx, 32
    rep     stosd
    add     rdi, (1920 - 32) * 4
    dec     edx
    jnz     .row
    pop     rax
    ret

; ---------------------------------------------------------------------------
; Hypervisor glue; the hypervisor itself is hv.c.
;
; hv_enter(params): the caller becomes the guest. Returns 1 (now as the guest)
; or 0 when AMD-V is missing (nothing changed). SysV ABI.
hv_enter:
    push    rbx
    push    rbp
    push    r12
    push    r13
    push    r14
    push    r15
    pushfq
    cli
    sidt    [guest_idtr]
    mov     r12, rsp
    mov     rsi, rsp                ; guest RSP at hv_resume
    lea     rdx, [hv_resume]        ; guest RIP
    lea     rax, [pcpu_raw + 0x7FFF]    ; CPU 0's 32 KB block (vmcb, hsave, state, stack)
    and     rax, -0x8000
    lea     rsp, [rax + 0x8000]
    call    hv_setup
    test    eax, eax
    jnz     hv_loop
    mov     rsp, r12
    popfq
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbp
    pop     rbx
    xor     eax, eax
    ret
hv_resume:                          ; first instruction of the guest; RAX = 1
    popfq
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rbp
    pop     rbx
    ret

hv_loop:
    ; this CPU's block: 32 KB aligned, VMCB first, the stack at its top
    lea     rax, [rsp - 8]
    and     rax, -0x8000
    lea     rsp, [rax + 0x8000]
    vmrun
    ; #VMEXIT: GIF = 0, the other registers are the guest's
    push    r15
    push    r14
    push    r13
    push    r12
    push    r11
    push    r10
    push    r9
    push    r8
    push    rdi
    push    rsi
    push    rbp
    push    rdx
    push    rcx
    push    rbx
    mov     rdi, rsp
    call    hv_exit
    test    eax, eax
    jz      .go
    stgi                            ; take the held NMI here (hv_nmi_entry)
    nop
    nop
    clgi
.go:
    pop     rbx
    pop     rcx
    pop     rdx
    pop     rbp
    pop     rsi
    pop     rdi
    pop     r8
    pop     r9
    pop     r10
    pop     r11
    pop     r12
    pop     r13
    pop     r14
    pop     r15
    jmp     hv_loop

; another CPU, from the trampoline: 64-bit, host page tables, rsp = its block's top
hv_ap_entry:
    call    hv_ap_main              ; does not return

; hv_ap_go: first VMRUN of an AP's guest, registers as after INIT
hv_ap_go:
    xor     ebx, ebx
    xor     ecx, ecx
    xor     edx, edx
    xor     ebp, ebp
    xor     esi, esi
    xor     edi, edi
    xor     r8d, r8d
    xor     r9d, r9d
    xor     r10d, r10d
    xor     r11d, r11d
    xor     r12d, r12d
    xor     r13d, r13d
    xor     r14d, r14d
    xor     r15d, r15d
    jmp     hv_loop

; host IDT entries
hv_nmi_entry:
    iretq
hv_gp_entry:                        ; error code on the stack
    cmp     byte [msr_probe], 0
    je      .fault
    mov     byte [msr_fault], 1
    add     qword [rsp + 8], 2      ; skip the 2-byte RDMSR/WRMSR
    add     rsp, 8
    iretq
.fault:
    mov     edi, 13
    mov     rsi, [rsp + 8]
    jmp     hv_fault_common
hv_fault_entry:
    mov     edi, 0xFF
    mov     rsi, [rsp]
hv_fault_common:
    and     rsp, -16
    call    hv_host_fault
.h:
    cli
    hlt
    jmp     .h

; ---------------------------------------------------------------------------
; AP trampoline: copied to a page below 1 MB, entered by SIPI in real mode.
; hv.c patches t_gdtr, t_ptr32, t_ptr64 (absolute), t_cr3, t_stack, t_entry.
    align   16
tramp_start:
bits 16
    cli
    cld
    mov     ax, cs
    mov     ds, ax
    mov     byte [t_prog - tramp_start], 1          ; progress: real mode
    xor     ebx, ebx
    mov     bx, ax
    shl     ebx, 4                  ; the page's linear address
    o32 lgdt [t_gdtr - tramp_start]
    mov     eax, cr0
    or      eax, 1
    mov     cr0, eax
    o32 jmp far [t_ptr32 - tramp_start]
bits 32
t_32:
    mov     ax, 0x10
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     byte [ebx + t_prog - tramp_start], 2    ; 32-bit
    mov     eax, cr4
    or      eax, 0x620              ; PAE, OSFXSR, OSXMMEXCPT (the AES code uses SSE)
    mov     cr4, eax
    mov     eax, [ebx + t_cr3 - tramp_start]
    mov     cr3, eax
    mov     ecx, 0xC0000080
    rdmsr
    or      eax, 0x100              ; LME
    wrmsr
    mov     eax, cr0
    and     eax, 0x9FFFFFFB         ; caches on (CD, NW off), no x87 emulation (EM)
    or      eax, 0x80000022         ; PG, NE, MP
    mov     cr0, eax
    jmp     far [ebx + t_ptr64 - tramp_start]
bits 64
t_64:
    mov     ax, 0x10
    mov     ds, ax
    mov     es, ax
    mov     ss, ax
    mov     ebx, ebx
    mov     byte [rbx + t_prog - tramp_start], 3    ; long mode
    mov     rsp, [rbx + t_stack - tramp_start]
    mov     rax, [rbx + t_entry - tramp_start]
    jmp     rax
    align   8
t_gdt:
    dq 0
    dq 0x00AF9A000000FFFF           ; 0x08 code, long mode
    dq 0x00CF92000000FFFF           ; 0x10 data
    dq 0x00CF9A000000FFFF           ; 0x18 code, 32-bit
t_gdtr:
    dw 31
    dd 0
    align   8
t_ptr32:
    dd 0
    dw 0x18
    align   8
t_ptr64:
    dd 0
    dw 0x08
    align   8
t_cr3:
    dq 0
t_stack:
    dq 0
t_entry:
    dq 0
t_prog:
    dq 0
tramp_end:

; ---------------------------------------------------------------------------
    align   16
gdt:
    dq 0
    dq 0x00AF9A000000FFFF           ; 0x08 code, long mode
    dq 0x00CF92000000FFFF           ; 0x10 data
gdt_end:
gdtr:
    dw gdt_end - gdt - 1
    dq 0
guest_idtr:
    dw 0
    dq 0
msr_probe:
    db 0
msr_fault:
    db 0
    align   16
tss:
    times 104 db 0

    align   4096
pml4:   times 512 dq 0
pdpt:   times 512 dq 0
vmcb:   times 4096 db 0
hsave:  times 4096 db 0
msrpm:  times 8192 db 0
iopm:   times 12288 db 0
        times 16384 db 0
hv_stack_top:
        times 4096 db 0
stack_top:
