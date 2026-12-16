.section .crt0,"ax"
.arm
.global _start
_start:
    b real_start
    .fill 188,1,0
real_start:
    mov r0, #0x12
    msr cpsr_c, r0
    ldr sp, =0x03007FA0
    mov r0, #0x1F
    msr cpsr_c, r0
    ldr sp, =0x03007F00
    ldr r0, =__data_load
    ldr r1, =__data_start
    ldr r2, =__data_end
1:  cmp r1, r2
    ldrlo r3, [r0], #4
    strlo r3, [r1], #4
    blo 1b
    ldr r1, =__bss_start
    ldr r2, =__bss_end
    mov r3, #0
2:  cmp r1, r2
    strlo r3, [r1], #4
    blo 2b
    ldr r0, =0x03007FFC
    ldr r1, =irq_handler
    str r1, [r0]
    ldr r0, =main
    mov lr, pc
    bx r0
3:  b 3b

@ Nesting IRQ handler (librfu waits for serial interrupts inside its callbacks).
irq_handler:
    mov r3, #0x04000000
    add r3, r3, #0x200
    ldr r2, [r3]
    and r1, r2, r2, lsr #16
    strh r1, [r3, #2]
    ldr r0, =0x03007FF8
    ldrh r2, [r0]
    orr r2, r2, r1
    strh r2, [r0]
    mrs r2, spsr
    stmfd sp!, {r2, lr}
    mrs r2, cpsr
    bic r2, r2, #0xDF
    orr r2, r2, #0x1F
    msr cpsr_c, r2
    stmfd sp!, {lr}
    mov r0, r1
    ldr r2, =irq_dispatch
    mov lr, pc
    bx r2
    ldmfd sp!, {lr}
    mrs r2, cpsr
    bic r2, r2, #0xDF
    orr r2, r2, #0x92
    msr cpsr_c, r2
    ldmfd sp!, {r2, lr}
    msr spsr_cxsf, r2
    bx lr
.pool
