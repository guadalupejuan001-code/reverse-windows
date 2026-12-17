# memset con una sola instrucción: REP STOSQ de n palabras con 0x01 en cada byte.
.intel_syntax noprefix
.text
.globl bench
bench:
    mov rcx, rdi
    mov rdi, 0x800000
    movabs rax, 0x0101010101010101
    rep stosq
    mov rax, rdi
    ret
