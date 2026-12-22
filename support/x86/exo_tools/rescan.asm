; Z:\RESCAN.COM — Flush DOS disk buffers & BIOS FDC/CD caches
bits 16
org 0x100

start:
    mov ah, 0x0D
    int 0x21
    xor ax, ax
    xor dx, dx
    int 0x13
    xor ax, ax
    mov dl, 1
    int 0x13
    mov ax, 0x4C00
    int 0x21
