; Z:\EXOEXIT.COM — Flush DOS disk caches and notify HPS to return to MiSTer OSD
bits 16
org 0x100

start:
    call exo_flush_media
    mov si, pfx_exit
    call exo_send_psp_cmd
    mov ax, 0x4C00
    int 0x21

pfx_exit: db "@EXO:EXIT ", 0

%include "exo_ata.inc"
