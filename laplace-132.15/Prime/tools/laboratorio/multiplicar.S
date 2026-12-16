# Como RSA: acumula n veces A(512 bits) x b(64 bits) sobre un acumulador de 576 bits
# con MUL y ADC. Devuelve el XOR de las nueve palabras del acumulador.
.intel_syntax noprefix
.text
.globl bench
bench:
    mov r9, rdi
    movabs rbx, 0x9e3779b97f4a7c15
1:  xor r8d, r8d
    xor esi, esi
2:  mov rax, qword ptr [0x600000 + rsi*8]
    mul rbx
    add rax, r8
    adc rdx, 0
    add qword ptr [0x600100 + rsi*8], rax
    adc rdx, 0
    mov r8, rdx
    inc rsi
    cmp rsi, 8
    jne 2b
    add qword ptr [0x600140], r8
    add rbx, 2
    dec r9
    jnz 1b
    xor eax, eax
    xor esi, esi
3:  xor rax, qword ptr [0x600100 + rsi*8]
    inc rsi
    cmp rsi, 9
    jne 3b
    ret
