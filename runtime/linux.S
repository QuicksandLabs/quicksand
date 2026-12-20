.text
.global linux_call
.hidden linux_call
.type linux_call, @function
linux_call:
    mov %rdi, %rax
    mov %rsi, %rdi
    mov %rdx, %rsi
    mov %rcx, %rdx
    mov %r8, %r10
    mov %r9, %r8
    mov 8(%rsp), %r9
    syscall
    ret
.size linux_call, .-linux_call

.section .text.rt_output_zf,"ax",@progbits
.global rt_output_zf
.hidden rt_output_zf
.type rt_output_zf, @function
rt_output_zf:
.Lwrite:
    push $1
    pop %rax
    syscall
    cmp $-4, %eax
    je .Lwrite
    test %eax, %eax
    jle .Lfailed
    add %rax, %rsi
    sub %rax, %rdx
    jnz .Lwrite
    ret
.Lfailed:
    or $-1, %eax
    ret
.size rt_output_zf, .-rt_output_zf

.section .text.rt_terminate,"ax",@progbits
.global rt_terminate
.hidden rt_terminate
.type rt_terminate, @function
rt_terminate:
    push $2
    pop %rdi
    call rt_output_zf
    dec %edi
    push $60
    pop %rax
    syscall
    ud2
.size rt_terminate, .-rt_terminate

.section .text.start_thread,"ax",@progbits
.global start_thread
.hidden start_thread
.type start_thread, @function
start_thread:
    mov %rdi, %r8
    mov %rcx, %r9
    mov %rdx, %r10
    mov $0x350f00, %edi
    mov $56, %eax
    syscall
    test %rax, %rax
    je .Lworker
    ret
.Lworker:
    mov %r8, %rdi
    call *%r9
    mov $60, %eax
    xor %edi, %edi
    syscall
    ud2
.size start_thread, .-start_thread

.section .text.sim_switch,"ax",@progbits
.global sim_switch
.hidden sim_switch
.type sim_switch, @function
sim_switch:
    push %rbp
    push %rbx
    push %r12
    push %r13
    push %r14
    push %r15
    mov %rsp, (%rdi)
    mov %rsi, %rsp
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbx
    pop %rbp
    mov %rdx, %rdi
    ret
.size sim_switch, .-sim_switch

.section .note.GNU-stack,"",@progbits
