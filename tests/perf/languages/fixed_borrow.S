/* Linux x86-64 reference for the valid positive decimal count domain.
   The same two noinline calls and packed five-element sample are used.
   The read and decimal output are deliberately minimal, not a general runtime. */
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
    sub $40, %rsp
    and $255, %edi
    mov %edi, (%rsp)
    lea 1(%rdi), %eax
    mov %eax, 4(%rsp)
    lea 2(%rdi), %eax
    mov %eax, 8(%rsp)
    lea 3(%rdi), %eax
    mov %eax, 12(%rsp)
    lea 4(%rdi), %eax
    mov %eax, 16(%rsp)
    mov %rsp, %rdi
    call inspect
    add $40, %rsp
    ret

inspect:
    xor %eax, %eax
    xor %r8d, %r8d
    xor %ecx, %ecx
    mov 8(%rdi), %edx
cells:
    mov (%rdi,%rcx,4), %esi
    add %esi, %eax
    jo fail
    cmp %edx, %esi
    sete %r9b
    movzbl %r9b, %r9d
    add %r9d, %r8d
    inc %ecx
    cmp $5, %ecx
    jb cells
    add (%rdi), %eax
    jo fail
    add %r8d, %eax
    jo fail
    ret

.section .note.GNU-stack,"",@progbits
