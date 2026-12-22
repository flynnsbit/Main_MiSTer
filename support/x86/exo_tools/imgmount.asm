; Z:\IMGMOUNT.COM — Native DOSBox IMGMOUNT command for MiSTer eXoDOS / QEMU
; Forwards exact DOSBox imgmount args to HPS via ATA 0xFA "@EXO:IMGMOUNT ..."
; and refreshes DOS/BIOS media caches so newly mounted CD/floppy is live immediately.
bits 16
org 0x100

start:
    mov si, pfx_imgmount
    call exo_send_psp_cmd
    push ax
    call exo_flush_media
    pop ax
    mov ah, 0x4C
    int 0x21

pfx_imgmount: db "@EXO:IMGMOUNT ", 0

%include "exo_ata.inc"
