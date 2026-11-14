/* Instruction-derived Cortex-M3 exception port. The assembly is required for
 * register-frame and exception-return semantics; there is no binary incbin.
 * Fixed SRAM addresses match stock. Only branch/literal locations relocate. */
.syntax unified
.cpu cortex-m3
.thumb
.text
.align 2

/* Stock 0x08032b5c..0x08032ba2. */
.global r128_pendsv
.type r128_pendsv, %function
.thumb_func
r128_pendsv:
    mrs r0, psp
    isb
    ldr r3, =0x200038a4
    ldr r2, [r3]
    stmdb r0!, {r4-r11}
    str r0, [r2]
    push {r3, lr}
    mov.w r0, #0x0b
    msr basepri, r0
    dsb
    isb
    bl r128_switch_context
    mov.w r0, #0
    msr basepri, r0
    pop {r3, lr}
    ldr r1, [r3]
    ldr r0, [r1]
    ldmia r0!, {r4-r11}
    msr psp, r0
    isb
    bx lr
.size r128_pendsv, .-r128_pendsv

/* Stock 0x08032ba2..0x08032bc2. */
.global r128_svc
.type r128_svc, %function
.thumb_func
r128_svc:
    ldr r3, =0x200038a4
    ldr r1, [r3]
    ldr r0, [r1]
    ldmia r0!, {r4-r11}
    msr psp, r0
    isb
    mov.w r0, #0
    msr basepri, r0
    orr lr, lr, #0x0d
    bx lr
.size r128_svc, .-r128_svc

/* Stock 0x08032bc2..0x08032bda. */
.global r128_start_first_task
.type r128_start_first_task, %function
.thumb_func
r128_start_first_task:
    ldr r0, =0xe000ed08
    ldr r0, [r0]
    ldr r0, [r0]
    msr msp, r0
    cpsie i
    cpsie f
    dsb
    isb
    svc #0
.size r128_start_first_task, .-r128_start_first_task
.ltorg
#ifdef TC22_RUNTIME_APPLICATION
.global PendSV_Handler
.thumb_set PendSV_Handler, r128_pendsv
.global SVC_Handler
.thumb_set SVC_Handler, r128_svc
#endif
.section .note.GNU-stack,"",%progbits
