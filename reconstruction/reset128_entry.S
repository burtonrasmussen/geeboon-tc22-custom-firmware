/* Stock reset veneer at 0x08037d1c. The application's runtime entry currently
 * uses imported initializer data plus explicit C pointer relocation. */
.syntax unified
.cpu cortex-m3
.thumb
.text
.align 2
.global r128_reset_entry
.type r128_reset_entry, %function
.thumb_func
r128_reset_entry:
    ldr r0, =r128_system_init
    blx r0
    ldr r0, =r128_application_runtime
    bx r0
.size r128_reset_entry, .-r128_reset_entry
.ltorg
#ifdef TC22_RUNTIME_APPLICATION
.global Reset_Handler
.thumb_set Reset_Handler, r128_reset_entry
#endif
.section .note.GNU-stack,"",%progbits
