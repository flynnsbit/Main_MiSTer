; Z:\KEYB.COM — Clean DOSBox KEYB stub (returns 0 silently)
bits 16
org 0x100
start:
    mov ax, 0x4C00
    int 0x21
