# Entrada común: pila propia, recarga CR3 para que valgan las páginas que el
# anfitrión añadió, llama a bench(rdi) y se detiene. El resultado queda en RAX.
.intel_syntax noprefix
.section .text.inicio,"ax"
.globl _start
_start:
    mov rsp, 0x3ff000
    mov rax, 0x1000
    mov cr3, rax
    call bench
    hlt
1:  jmp 1b
