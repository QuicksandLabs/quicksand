/* Linux x86-64 reference for the valid positive decimal count domain.
   Two separate calls: sample forms a three-cell local scalar pack; trim
   returns its suffix as pointer/count without retaining or allocating.
   Input/output are minimal, not a general language runtime. */
.text
.globl _start
_start:
    sub $32, %rsp
    xor %eax, %eax
    xor %edi, %edi
    mov %rsp, %rsi
    mov $32, %edx
    syscall
    test %rax, %rax
    jle fail
    mov %rax, %r8
    xor %r12d, %r12d
    xor %ecx, %ecx
parse:
    cmp %r8, %rcx
    jae parsed
    movzbl (%rsp,%rcx), %eax
    cmp $10, %al
    je parsed
    sub $48, %eax
    cmp $9, %eax
    ja fail
    imul $10, %r12d, %r12d
    jo fail
    add %eax, %r12d
    jo fail
    cmp $16000000, %r12d
    ja fail
    inc %rcx
    jmp parse
parsed:
    test %r12d, %r12d
    jle fail
    add $32, %rsp
    xor %r14d, %r14d
    mov $1, %r13d
iterate:
    mov %r13d, %edi
    call sample
    cltq
    add %rax, %r14
    jo fail
    inc %r13d
    cmp %r12d, %r13d
    jle iterate
    mov %r14, %rax
    sub $32, %rsp
    lea 31(%rsp), %rsi
    movb $10, (%rsi)
    mov $10, %r8d
digits:
    xor %edx, %edx
    div %r8
    add $48, %dl
    dec %rsi
    mov %dl, (%rsi)
    test %rax, %rax
    jne digits
    lea 32(%rsp), %rdx
    sub %rsi, %rdx
    mov $1, %eax
    mov $1, %edi
    syscall
    xor %edi, %edi
    mov $60, %eax
    syscall
fail:
    mov $1, %edi
    mov $60, %eax
    syscall

sample:
    sub $24, %rsp
    mov %edi, (%rsp)
    lea 1(%rdi), %eax
    mov %eax, 4(%rsp)
    lea 2(%rdi), %eax
    mov %eax, 8(%rsp)
    mov %rsp, %rdi
    mov $3, %esi
    call trim
    xor %ecx, %ecx
    xor %edi, %edi
cells:
    cmp %rdx, %rcx
    jae summed
    add (%rax,%rcx,4), %edi
    jo fail
    inc %rcx
    jmp cells
summed:
    mov %edi, %eax
    add $24, %rsp
    ret

trim:
    test %rsi, %rsi
    jz fail
    lea 4(%rdi), %rax
    lea -1(%rsi), %rdx
    ret

.section .note.GNU-stack,"",@progbits
