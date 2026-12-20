.section .text
image:
    .byte 0x7f, 69, 76, 70, 2, 1, 1
    .zero 9
    .short 3, 62
    .long 1
    .quad entry - image, 64, 0
    .long 0
    .short 64, 56
.ifdef CHECKED
    .short 2
.else
    .short 1
.endif
    .short 0, 0, 0
    .long 1, 5
    .quad 0, 0, 0, end - image, end - image, 4096
.ifdef CHECKED
    .long 0x6474e551, 6
    .quad 0, 0, 0, 0, 0, 16
.endif
entry:
.ifdef CHECKED
    xor %edx, %edx
    push %rdx
    push %rdx
    push %rdx
    push $1
    mov %rsp, %rsi
    push $13
    pop %rax
    mov %eax, %edi
    push $8
    pop %r10
    syscall
    test %eax, %eax
    jnz signal_failure
    push $1
    pop %rdi
    lea message(%rip), %rsi
    .byte 0x6a, message_length
    pop %rdx
    call write_all
    jnz write_failure
.else
    push $1
    pop %rax
    mov %eax, %edi
    lea message(%rip), %rsi
    .byte 0x6a, message_length
    pop %rdx
    syscall
.endif
    xor %edi, %edi
exit:
    push $60
    pop %rax
    syscall
.ifdef CHECKED
signal_failure:
    lea signal_error(%rip), %rsi
    .byte 0x6a, signal_length
    pop %rdx
    jmp report
write_failure:
    lea write_error(%rip), %rsi
    .byte 0x6a, write_length
    pop %rdx
report:
    push $2
    pop %rdi
    call write_all
    dec %edi
    jmp exit
write_all:
    push $1
    pop %rax
    syscall
    cmp $-4, %eax
    je write_all
    test %eax, %eax
    jle failed
    add %rax, %rsi
    sub %rax, %rdx
    jnz write_all
    ret
failed:
    or $1, %eax
    ret
signal_error:
    .ascii "qs unverified x86-64-v3: output setup failed\n"
    .set signal_length, . - signal_error
write_error:
    .ascii "err at line 1: WriteFailed\n"
    .set write_length, . - write_error
.endif
message:
    .ascii "Hello, world!\n"
    .set message_length, . - message
end:
