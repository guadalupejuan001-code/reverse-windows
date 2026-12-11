# Programa de 32 bits (i386) sin libc: comprueba que Mundo X corre el modo
# compatibilidad de x86-64 bajo Linux. Suma 1..100000 en un bucle, la imprime
# en decimal con write() y sale con exit(), por int 0x80.
        .code32
        .globl _start
        .text
_start:
        xorl    %eax, %eax
        movl    $1, %ecx
1:      addl    %ecx, %eax          # eax = 1 + 2 + ... + 100000 = 5000050000 mod 2^32
        incl    %ecx
        cmpl    $100000, %ecx
        jbe     1b
        movl    %eax, %esi          # value to print (705082704)
        leal    buf+16, %edi        # write digits backwards
        movb    $'\n', (%edi)
        movl    $1, %ebx            # length so far
        movl    $10, %ecx
2:      xorl    %edx, %edx
        divl    %ecx
        addb    $'0', %dl
        decl    %edi
        movb    %dl, (%edi)
        incl    %ebx
        testl   %eax, %eax
        jnz     2b
        movl    $4, %eax            # write(1, prefix, 13)
        pushl   %ebx
        pushl   %edi
        movl    $1, %ebx
        leal    prefix, %ecx
        movl    $prefix_len, %edx
        int     $0x80
        popl    %ecx                # write(1, digits, n)
        popl    %edx
        movl    $4, %eax
        movl    $1, %ebx
        int     $0x80
        movl    $1, %eax            # exit(0)
        xorl    %ebx, %ebx
        int     $0x80
        .data
prefix: .ascii  "hola desde 32 bits: "
        .set    prefix_len, . - prefix
buf:    .space  17
        .section .note.GNU-stack,"",@progbits  # pila no ejecutable
