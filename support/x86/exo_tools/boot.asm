; Z:\BOOT.COM — Native DOSBox BOOT command for MiSTer eXoDOS / QEMU
; Sends "@EXO:BOOT <args>" via ATA 0xFA so HPS mounts the PC-booter floppy/HDD
; image(s), sets boot order, and resets the machine directly into the booter.
bits 16
org 0x100

start:
    call exo_flush_media
    mov si, pfx_boot
    call exo_send_psp_cmd
    test al, al
    jnz .fail
    ; Wait briefly if hardware reset is async
    mov cx, 0xFFFF
.wait_rst:
    nop
    loop .wait_rst
    mov ax, 0x4C00
    int 0x21
.fail:
    mov ax, 0x4C01
    int 0x21

pfx_boot: db "@EXO:BOOT ", 0

%include "exo_ata.inc"
