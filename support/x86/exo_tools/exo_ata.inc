; exo_ata.inc — Shared MiSTer / QEMU ATA 0xFA "@EXO:" Hypercall routine
; Real-mode 16-bit .COM helper (DS=ES=CS).
;
; Usage:
;   Set SI = pointer to NUL-terminated command prefix (e.g. "@EXO:IMGMOUNT ")
;   Call exo_send_psp_cmd
;   Returns: AL = 0 on success, 1 on error (CY set on error).
;
; Protocol:
;   Primary IDE 0x1F0..0x1F7, drive 0 (0xE0), sector_count=1, cmd=0xFA.
;   Writes 256 words (512 bytes) containing NUL-terminated "@EXO:<CMD> <args>".
;   Polls BSY=0 using BIOS tick counter 0040:006Ch (30s timeout, CPU-speed independent).

IDE_DATA    equ 0x1F0
IDE_ERR     equ 0x1F1
IDE_SCNT    equ 0x1F2
IDE_LBA0    equ 0x1F3
IDE_LBA1    equ 0x1F4
IDE_LBA2    equ 0x1F5
IDE_DRV     equ 0x1F6
IDE_STAT    equ 0x1F7
IDE_CMD     equ 0x1F7

; Build 512-byte packet: prefix at SI + trimmed PSP command tail -> exo_pkt
; Then send over ATA 0xFA.
exo_send_psp_cmd:
    push bx
    push cx
    push dx
    push si
    push di

    ; Zero the 512-byte packet buffer
    mov di, exo_pkt
    mov cx, 256
    xor ax, ax
    cld
    rep stosw

    ; Copy prefix from SI
    mov di, exo_pkt
.copy_pfx:
    lodsb
    test al, al
    jz .pfx_done
    stosb
    cmp di, exo_pkt + 508
    jb .copy_pfx
.pfx_done:

    ; Append PSP command tail ([80h] = len, [81h..] = chars)
    xor cx, cx
    mov cl, [0x80]
    mov si, 0x81
    ; Skip leading spaces / tabs
.skip_sp:
    test cx, cx
    jz .tail_done
    mov al, [si]
    cmp al, ' '
    je .sp_next
    cmp al, 9
    je .sp_next
    jmp .copy_tail
.sp_next:
    inc si
    dec cx
    jmp .skip_sp

.copy_tail:
    test cx, cx
    jz .tail_done
    lodsb
    cmp al, 0x0D
    je .tail_done
    cmp al, 0x0A
    je .tail_done
    stosb
    dec cx
    cmp di, exo_pkt + 510
    jb .copy_tail
.tail_done:
    ; Trim trailing spaces
.trim_end:
    cmp di, exo_pkt
    jbe .nul_term
    cmp byte [di - 1], ' '
    jne .nul_term
    dec di
    jmp .trim_end
.nul_term:
    mov byte [di], 0

    call exo_send_raw_pkt

    pop di
    pop si
    pop dx
    pop cx
    pop bx
    ret

; Send pre-built 512-byte packet at exo_pkt via ATA 0xFA
; Returns AL = 0 (CF=0) if OK, AL = 1 (CF=1) if error/timeout
exo_send_raw_pkt:
    push bx
    push cx
    push dx
    push si
    push es

    ; Wait for IDE BSY == 0
    call exo_wait_not_bsy
    jc .err

    ; Select Primary Master (LBA bit + drive 0 + head 0 = 0xE0)
    mov dx, IDE_DRV
    mov al, 0xE0
    out dx, al
    call exo_io_delay

    call exo_wait_not_bsy
    jc .err

    ; Sector count = 1, LBA = 0
    mov dx, IDE_SCNT
    mov al, 1
    out dx, al
    inc dx
    xor al, al
    out dx, al          ; 1F3
    inc dx
    out dx, al          ; 1F4
    inc dx
    out dx, al          ; 1F5

    ; Issue MiSTer vendor command 0xFA
    mov dx, IDE_CMD
    mov al, 0xFA
    out dx, al
    call exo_io_delay

    ; Wait for BSY=0 and DRQ=1
    call exo_wait_drq
    jc .err

    ; Transfer 256 words (512 bytes)
    mov dx, IDE_DATA
    mov si, exo_pkt
    mov cx, 256
    cld
    rep outsw

    ; Wait for host to complete hypercall (BSY=0)
    call exo_wait_not_bsy
    jc .err

    ; Check ERR bit (bit 0)
    mov dx, IDE_STAT
    in al, dx
    test al, 0x01
    jnz .err

    xor al, al
    clc
    jmp .done

.err:
    mov al, 1
    stc
.done:
    pop es
    pop si
    pop dx
    pop cx
    pop bx
    ret

exo_io_delay:
    push dx
    push ax
    mov dx, IDE_STAT
    in al, dx
    in al, dx
    in al, dx
    in al, dx
    pop ax
    pop dx
    ret

; Wait until BSY (0x80) clears, using BIOS 18.2 Hz tick timeout (~30s = 546 ticks)
exo_wait_not_bsy:
    push bx
    push dx
    push es
    xor ax, ax
    mov es, ax
    mov bx, [es:0x046C]
    mov dx, IDE_STAT
.loop:
    in al, dx
    test al, 0x80
    jz .ok
    mov ax, [es:0x046C]
    sub ax, bx
    cmp ax, 546
    jb .loop
    stc
    jmp .ret
.ok:
    clc
.ret:
    pop es
    pop dx
    pop bx
    ret

; Wait until BSY=0 and DRQ=1 (or ERR=1)
exo_wait_drq:
    push bx
    push dx
    push es
    xor ax, ax
    mov es, ax
    mov bx, [es:0x046C]
    mov dx, IDE_STAT
.loop:
    in al, dx
    test al, 0x80
    jnz .chk_to
    test al, 0x01
    jnz .fail
    test al, 0x08
    jnz .ok
.chk_to:
    mov ax, [es:0x046C]
    sub ax, bx
    cmp ax, 182         ; ~10s for DRQ
    jb .loop
.fail:
    stc
    jmp .ret
.ok:
    clc
.ret:
    pop es
    pop dx
    pop bx
    ret

; Flush DOS disk buffers and reset BIOS FDC so new media is immediately visible
exo_flush_media:
    push ax
    push dx
    mov ah, 0x0D        ; DOS Disk Reset (flush buffers)
    int 0x21
    xor ax, ax          ; BIOS Reset FDD A:
    xor dx, dx
    int 0x13
    xor ax, ax          ; BIOS Reset FDD B:
    mov dl, 1
    int 0x13
    pop dx
    pop ax
    ret

exo_pkt: times 512 db 0
