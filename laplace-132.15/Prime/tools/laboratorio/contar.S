# Registros: suma n + (n-1) + ... + 1. Tres instrucciones por vuelta.
.intel_syntax noprefix
.text
.globl bench
bench:
    xor eax, eax
    mov rcx, rdi
1:  add rax, rcx
    dec rcx
    jnz 1b
    ret
