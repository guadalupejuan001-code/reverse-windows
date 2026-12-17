# Synthetic clock-broadcast guest for tests/work_clock_test.cpp: an HPET edge on
# the boot CPU, which sends vector 0xd2 to every other processor, as the HAL
# does in the v81 evidence. Entry 0x8100 in long mode with IF clear, for the
# boot CPU and every AP. Parameters and counters live at 0x30000 (see the test).
# Regenerate the bytes in work_clock_guest.inc with:
#   as --64 -o g.o work_clock_guest.s && ld -Ttext=0x8100 --oformat binary -o g.bin g.o
.intel_syntax noprefix
.code64
.text
.globl _start
_start:
    mov eax, 1
    cpuid
    shr ebx, 24
    mov esi, ebx                    # APIC id
    lgdt [0x5100]
    mov eax, 0x10
    mov ss, eax
    mov ds, eax
    mov es, eax
    mov esp, esi
    shl esp, 12
    add esp, 0x41000                # one 4 KiB stack per processor
    lea rax, [rip + 1f]
    push 0x18
    push rax
    lretq
1:  lidt [0x5200]
    mov ebp, 0x30000
    mov ebx, 0xfee00000
    mov dword ptr [rbx + 0xf0], 0x1ff
    lock inc qword ptr [rbp + 0x08] # processors that reached long mode
    test esi, esi
    jnz ap
    mov edi, 0xfec00000             # I/O APIC line 16 -> vector 0xd1 on APIC 0
    mov dword ptr [rdi], 0x31
    mov dword ptr [rdi + 0x10], 0
    mov dword ptr [rdi], 0x30
    mov dword ptr [rdi + 0x10], 0xd1
    mov edi, 0xfed00000             # HPET timer 0: periodic, line 16
    mov dword ptr [rdi + 0x100], 0x204c
    mov eax, [rbp + 0x100]
    mov qword ptr [rdi + 0x108], rax
    mov dword ptr [rdi + 0x10], 1
bsp_idle:
    sti
    hlt
    mov ecx, [rbp + 0x108]          # work after each wake on the clock owner
2:  dec ecx
    jnz 2b
    jmp bsp_idle
ap:
    mov eax, [rbp + 0x118]          # mask of processors that carry real work
    bt eax, esi
    jc worker
ap_idle:
    sti
    hlt
    mov ecx, [rbp + 0x110]          # work after each wake on an idle processor
3:  dec ecx
    jnz 3b
    jmp ap_idle
worker:
    lea r8, [rbp + rsi*8 + 0x200]
    sti
4:  inc qword ptr [r8]
    jmp 4b

.org 0x100
isr_d1:                             # clock owner: HPET edge
    push rax
    push rcx
    push rbx
    mov ebx, 0xfee00000
    mov dword ptr [rbx + 0x300], 0x000c00d2   # all excluding self
    mov eax, 0x30000
    inc qword ptr [rax]
    mov ecx, [rax + 0x120]
5:  dec ecx
    jnz 5b
    mov dword ptr [rbx + 0xb0], 0
    pop rbx
    pop rcx
    pop rax
    iretq

.org 0x180
isr_d2:                             # every other processor: clock IPI
    push rax
    push rcx
    push rbx
    mov eax, 0x30000
    mov ecx, [rax + 0x128]
6:  dec ecx
    jnz 6b
    mov ebx, 0xfee00000
    mov dword ptr [rbx + 0xb0], 0
    pop rbx
    pop rcx
    pop rax
    iretq
