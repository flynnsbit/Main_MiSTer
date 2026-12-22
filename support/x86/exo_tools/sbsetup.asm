; Z:\SBSETUP.COM — Program z486 / SB16 hardware IRQ, DMA, and SBPro mode
; Usage: SBSETUP <irq> <dma> <hdma> <sbp>
;   e.g. SBSETUP 7 1 5 0   (SB16 IRQ7 DMA1 HDMA5)
;        SBSETUP 5 1 5 0   (SB16 IRQ5 DMA1 HDMA5, e.g. Gobliiins)
;        SBSETUP 7 1 0 1   (SBPro2 IRQ7 DMA1, 8-bit compat mode)
;
; Matches z486_MiSTer/src/soc/sound/sound.v mixer regs 0x80 and 0x81:
;   reg 0x80: bit7=sbp, bits[3:1]=IRQ (02h=IRQ5, 04h=IRQ7, 08h=IRQ10)
;   reg 0x81: bit1=DMA1 (02h), bit5=HDMA5 (20h)
bits 16
org 0x100

start:
    xor cx, cx
    mov cl, [0x80]
    mov si, 0x81

    call parse_uint
    mov [cfg_irq], al
    call parse_uint
    mov [cfg_dma], al
    call parse_uint
    mov [cfg_hdma], al
    call parse_uint
    mov [cfg_sbp], al

    ; Build reg 0x80 value
    mov al, 0x04        ; default IRQ 7
    cmp byte [cfg_irq], 5
    jne .chk10
    mov al, 0x02        ; IRQ 5
    jmp .chk_sbp
.chk10:
    cmp byte [cfg_irq], 10
    jne .chk_sbp
    mov al, 0x08        ; IRQ 10
.chk_sbp:
    cmp byte [cfg_sbp], 0
    je .wr80
    or al, 0x80         ; SBPro mode
.wr80:
    mov ah, al
    mov al, 0x80
    call mix_wr

    ; Build reg 0x81 value (DMA1 = bit1, HDMA5 = bit5)
    mov ah, 0x02        ; DMA 1
    cmp byte [cfg_hdma], 5
    jne .wr81
    or ah, 0x20         ; HDMA 5
.wr81:
    mov al, 0x81
    call mix_wr

    ; Set clean full volumes on Master/Voice/FM/CD (0xF8 = max 5-bit)
    mov si, init_vols
.vloop:
    lodsw
    test al, al
    jz .done
    call mix_wr
    jmp .vloop

.done:
    mov ax, 0x4C00
    int 0x21

mix_wr:
    push dx
    mov dx, 0x224
    out dx, al
    inc dx
    mov al, ah
    out dx, al
    pop dx
    ret

; Parse unsigned int from SI (CX remaining) -> AL (default 0)
parse_uint:
    xor ax, ax
.sk:
    test cx, cx
    jz .ret
    mov bl, [si]
    cmp bl, ' '
    je .nx
    cmp bl, 9
    je .nx
    cmp bl, 0x0D
    je .ret
    jmp .dg
.nx:
    inc si
    dec cx
    jmp .sk
.dg:
    test cx, cx
    jz .ret
    mov bl, [si]
    cmp bl, '0'
    jb .ret
    cmp bl, '9'
    ja .ret
    sub bl, '0'
    mov bh, 10
    mul bh
    add al, bl
    inc si
    dec cx
    jmp .dg
.ret:
    ret

cfg_irq:  db 7
cfg_dma:  db 1
cfg_hdma: db 5
cfg_sbp:  db 0

init_vols:
    db 0x30, 0xF8       ; Master L
    db 0x31, 0xF8       ; Master R
    db 0x32, 0xF8       ; Voice L
    db 0x33, 0xF8       ; Voice R
    db 0x34, 0xF8       ; MIDI/FM L
    db 0x35, 0xF8       ; MIDI/FM R
    db 0x36, 0xF8       ; CD L
    db 0x37, 0xF8       ; CD R
    db 0x00, 0x00
