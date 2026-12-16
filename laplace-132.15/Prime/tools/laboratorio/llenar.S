# memset a mano: n palabras de 8 bytes a cero desde 8 MiB. Cuatro instrucciones por vuelta.
.intel_syntax noprefix
.text
.globl bench
bench:
    mov rcx, rdi
    mov rdx, 0x800000
    xor eax, eax
1:  mov qword ptr [rdx], rax
    add rdx, 8
    dec rcx
    jnz 1b
    mov rax, rdx
    ret
