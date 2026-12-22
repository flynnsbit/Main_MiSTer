; Z:\MOUNT.COM — Native DOSBox MOUNT command for MiSTer eXoDOS / QEMU
; - For "-t cdrom", "-t floppy", or "-u": sends "@EXO:MOUNT <args>" via ATA 0xFA
;   so HPS builds an on-the-fly ISO9660 (with exact -label) or FAT12 floppy image
;   and hot-mounts it on real hardware IDE 1-0 / FDD0!
; - For "mount c <path>" (without -t cdrom/floppy): silent no-op (C: is already mounted).
; - For other drives ("mount e <path>"): invokes @EXO:MOUNT and returns cleanly.
bits 16
org 0x100

start:
    ; Scan PSP command tail for "-t" or "-u"
    xor cx, cx
    mov cl, [0x80]
    mov si, 0x81

    ; Skip leading spaces to find first non-space char (drive letter or -u)
.skip1:
    test cx, cx
    jz .exit_ok
    mov al, [si]
    cmp al, ' '
    je .s1next
    cmp al, 9
    je .s1next
    jmp .got_first
.s1next:
    inc si
    dec cx
    jmp .skip1

.got_first:
    ; Check if first char is 'C' or 'c' followed by space
    mov bl, al
    and bl, 0xDF        ; uppercase
    cmp bl, 'C'
    jne .send_hyper
    cmp cx, 1
    je .exit_ok
    mov al, [si + 1]
    cmp al, ' '
    je .check_flags
    cmp al, 9
    je .check_flags
    cmp al, ':'
    jne .send_hyper

.check_flags:
    ; Check if "-t " appears anywhere in tail (e.g. mount c ... -t cdrom/floppy)
    push si
    push cx
.scan_t:
    cmp cx, 3
    jb .no_t_flag
    cmp byte [si], '-'
    jne .next_c
    mov al, [si + 1]
    and al, 0xDF
    cmp al, 'T'
    jne .next_c
    cmp byte [si + 2], ' '
    je .has_t_flag
.next_c:
    inc si
    dec cx
    jmp .scan_t

.has_t_flag:
    pop cx
    pop si
    jmp .send_hyper

.no_t_flag:
    pop cx
    pop si
    ; Plain "mount c <path>" — C: is already the container root!
    jmp .exit_ok

.send_hyper:
    mov si, pfx_mount
    call exo_send_psp_cmd
    push ax
    call exo_flush_media
    pop ax
    mov ah, 0x4C
    int 0x21

.exit_ok:
    mov ax, 0x4C00
    int 0x21

pfx_mount: db "@EXO:MOUNT ", 0

%include "exo_ata.inc"
