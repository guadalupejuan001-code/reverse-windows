# El cerrojo del muro: LOCK BTS para tomarlo, MOV para soltarlo, n veces.
# Devuelve 0 si siempre estuvo libre, 1 si alguna vez lo encontró tomado.
.intel_syntax noprefix
.text
.globl bench
bench:
    mov rcx, rdi
    mov rsi, 0x700000
1:  lock bts qword ptr [rsi], 0
    jc 2f
    mov qword ptr [rsi], 0
    dec rcx
    jnz 1b
    xor eax, eax
    ret
2:  mov eax, 1
    ret
