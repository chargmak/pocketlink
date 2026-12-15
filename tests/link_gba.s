@ GBA multiplayer link test ROM (assemble with tests/make_link_gba.sh).
@ The parent sends 0x1000+n, children send 0x2000+n. Every console stores the
@ four SIOMULTI registers after each transfer at 0x02000000 (8 bytes each).
    .arm
    .section .text
    .global _start
_start:
    b main
    .fill 0xB2 - 4, 1, 0        @ logo/title area (not checked by mGBA's HLE BIOS)
    .byte 0x96                  @ fixed value
    .fill 0xC0 - 0xB3, 1, 0
main:
    ldr r0, =0x04000100           @ I/O base + 0x100 (ARM halfword offsets are 8-bit)
    mov r1, #0
    strh r1, [r0, #0x34]       @ RCNT: serial mode
    ldr r1, =0x2003
    strh r1, [r0, #0x28]       @ SIOCNT: multiplayer, 115200 baud
    ldr r4, =0x02000000         @ results
    mov r5, #0                  @ transfer count
    mov r6, #0                  @ last SIOMULTI0 seen (children)
loop:
    cmp r5, #200
    beq done
    ldrh r1, [r0, #0x28]
    tst r1, #4                  @ SI: 0 = parent
    bne child
    tst r1, #8                  @ SD: everyone connected
    beq loop
    ldr r7, =20000              @ give the children time to update their data
delay:
    subs r7, r7, #1
    bne delay
    orr r2, r5, #0x1000
    strh r2, [r0, #0x2A]       @ SIOMLT_SEND
    ldrh r1, [r0, #0x28]
    orr r1, r1, #0x80
    strh r1, [r0, #0x28]       @ start
pwait:
    ldrh r1, [r0, #0x28]
    tst r1, #0x80
    bne pwait
    b store
child:
    orr r2, r5, #0x2000
    strh r2, [r0, #0x2A]
cwait:
    ldrh r2, [r0, #0x20]       @ parent's data changes on every transfer
    cmp r2, r6
    beq cwait
    mov r6, r2
cbusy:
    ldrh r1, [r0, #0x28]
    tst r1, #0x80
    bne cbusy
store:
    ldrh r2, [r0, #0x20]
    strh r2, [r4], #2
    ldrh r2, [r0, #0x22]
    strh r2, [r4], #2
    ldrh r2, [r0, #0x24]
    strh r2, [r4], #2
    ldrh r2, [r0, #0x26]
    strh r2, [r4], #2
    add r5, r5, #1
    b loop
done:
    b done
    .ltorg
