# Page-zeroing guest for tests/zero_fill_burst_test.cpp. Entry 0x8100 in long
# mode with IF clear, for the boot CPU and every AP. Processor 1 zeroes
# [0x30010] with [0x30000] calls of [0x30008] bytes each through the body of
# nt!KeZeroPages, byte for byte (ntoskrnl 10.0.19041, RVA 0x400950..0x400991).
# Processor 2 runs ordinary code until processor 1 finishes, if [0x30048] is
# set. Everyone else sleeps with interrupts enabled, as idle Windows processors do.
# Regenerate the bytes in zero_fill_guest.inc with:
#   as --64 -o g.o zero_fill_guest.s && ld -Ttext=0x8100 --oformat binary -o g.bin g.o
.intel_syntax noprefix
.code64
.text
.globl _start
_start:
    mov eax, 1
    cpuid
    shr ebx, 24
    mov esi, ebx                    # APIC id
    mov ebp, 0x30000
    lock inc qword ptr [rbp + 0x50] # processors that reached long mode
    cmp esi, 1
    je zero
    cmp esi, 2
    jne sleep
    cmp dword ptr [rbp + 0x48], 0
    jne busy
sleep:
    sti
    hlt
    jmp sleep

busy:                               # not a loop any operator recognizes
    mov rbx, [rbp + 0x40]
1:  inc rbx
    mov [rbp + 0x40], rbx
    cmp dword ptr [rbp + 0x18], 0
    je 1b
    cli
    hlt

zero:
    mov rax, cr4
    or eax, 0x600                   # OSFXSR, OSXMMEXCPT
    mov cr4, rax
    mov rax, cr0
    and eax, 0xfffffffb             # clear EM
    or eax, 2                       # MP
    mov cr0, rax
    mov eax, esi
    shl eax, 12
    lea esp, [eax + 0x41000]        # one 4 KiB stack per processor
    mov r12, [rbp + 0x00]           # calls
    mov r13, [rbp + 0x10]           # address
2:  mov rcx, r13
    mov rdx, [rbp + 0x08]
    # nt!KeZeroPages without its RET.
    .byte 0x66,0x0f,0xef,0xc0                   # pxor xmm0,xmm0
    .byte 0xb8,0x80,0x00,0x00,0x00              # mov eax,0x80
    .byte 0x48,0xc1,0xea,0x07                   # shr rdx,7
    .byte 0x0f,0x1f,0x00                        # nop dword ptr [rax]
    .byte 0x66,0x0f,0xe7,0x01                   # movntdq [rcx],xmm0
    .byte 0x66,0x0f,0xe7,0x41,0x10              # movntdq [rcx+0x10],xmm0
    .byte 0x66,0x0f,0xe7,0x41,0x20              # movntdq [rcx+0x20],xmm0
    .byte 0x66,0x0f,0xe7,0x41,0x30              # movntdq [rcx+0x30],xmm0
    .byte 0x48,0x03,0xc8                        # add rcx,rax
    .byte 0x66,0x0f,0xe7,0x41,0xc0              # movntdq [rcx-0x40],xmm0
    .byte 0x66,0x0f,0xe7,0x41,0xd0              # movntdq [rcx-0x30],xmm0
    .byte 0x48,0xff,0xca                        # dec rdx
    .byte 0x66,0x0f,0xe7,0x41,0xe0              # movntdq [rcx-0x20],xmm0
    .byte 0x66,0x0f,0xe7,0x41,0xf0              # movntdq [rcx-0x10],xmm0
    .byte 0x75,0xd1                             # jnz to the first movntdq
    .byte 0x0f,0xae,0xf8                        # sfence
    pushfq                          # the flags the last DEC and ADD left
    pop rax
    mov [rbp + 0x30], rax
    add [rbp + 0x58], rax           # and their sum over all calls
    add r13, [rbp + 0x08]
    dec r12
    jnz 2b
    mov [rbp + 0x20], rcx
    mov [rbp + 0x28], rdx
    mov dword ptr [rbp + 0x18], 1   # done
    cli
    hlt
