; Z:\MIXER.COM — Native DOSBox MIXER command for MiSTer eXoDOS / QEMU
; Sends "@EXO:MIXER <args>" to HPS AND programs SB16 mixer channels directly
; for MASTER, SB, FM, CDAUDIO, SPKR (e.g. MIXER MASTER 80:80 SB 100:100).
bits 16
org 0x100

start:
    mov si, pfx_mixer
    call exo_send_psp_cmd

    ; Walk tokens in PSP tail: <channel> <L[:R]>
    xor cx, cx
    mov cl, [0x80]
    mov si, 0x81

.tok_loop:
    call skip_ws
    test cx, cx
    jz .done
    cmp byte [si], 0x0D
    je .done

    ; Match channel prefix
    mov di, 0x0000      ; reg_l | (reg_r << 8)
    call match_chan
    test di, di
    jz .skip_word

    call skip_ws
    call parse_pct      ; AL = 0..31 (5-bit SB16 vol)
    mov bl, al          ; L vol
    mov bh, al          ; R vol defaults to L
    test cx, cx
    jz .set_vol
    cmp byte [si], ':'
    jne .set_vol
    inc si
    dec cx
    call parse_pct
    mov bh, al

.set_vol:
    ; Shift 5-bit value to upper 5 bits (<< 3) for SB16 mixer regs 0x30..0x37
    shl bl, 3
    shl bh, 3
    mov dx, di
    mov al, dl
    mov ah, bl
    call sb_wr
    test dh, dh
    jz .tok_loop
    mov al, dh
    mov ah, bh
    call sb_wr
    jmp .tok_loop

.skip_word:
    test cx, cx
    jz .done
    mov al, [si]
    cmp al, ' '
    je .tok_loop
    cmp al, 9
    je .tok_loop
    cmp al, 0x0D
    je .done
    inc si
    dec cx
    jmp .skip_word

.done:
    mov ax, 0x4C00
    int 0x21

sb_wr:
    push dx
    mov dx, 0x224
    out dx, al
    inc dx
    mov al, ah
    out dx, al
    pop dx
    ret

skip_ws:
    test cx, cx
    jz .r
    mov al, [si]
    cmp al, ' '
    je .n
    cmp al, 9
    je .n
    ret
.n:
    inc si
    dec cx
    jmp skip_ws
.r:
    ret

; Match channel name at SI -> DI = (reg_r << 8) | reg_l, advancing SI/CX
match_chan:
    push ax
    push bx
    mov bx, chan_tbl
.cloop:
    mov ax, [bx]        ; regs
    test ax, ax
    jz .no
    add bx, 2
    ; compare string at [bx]
    push si
    push cx
.cmp:
    mov dl, [bx]
    test dl, dl
    jz .chk_end
    test cx, cx
    jz .next_entry
    mov dh, [si]
    cmp dh, 'a'
    jb .up_ok
    cmp dh, 'z'
    ja .up_ok
    sub dh, 32
.up_ok:
    cmp dl, dh
    jne .next_entry
    inc bx
    inc si
    dec cx
    jmp .cmp
.chk_end:
    ; Must end at whitespace or end-of-tail
    test cx, cx
    jz .hit
    mov dh, [si]
    cmp dh, ' '
    je .hit
    cmp dh, 9
    je .hit
    cmp dh, 0x0D
    je .hit
.next_entry:
    pop cx
    pop si
    ; Advance BX past NUL terminator
.sk_nul:
    cmp byte [bx], 0
    je .sk_done
    inc bx
    jmp .sk_nul
.sk_done:
    inc bx
    jmp .cloop
.hit:
    add sp, 4           ; discard saved si/cx (keep advanced)
    mov di, ax
    pop bx
    pop ax
    ret
.no:
    xor di, di
    pop bx
    pop ax
    ret

; Parse integer 0..100+ at SI -> AL scaled to 0..31
parse_pct:
    push bx
    push dx
    xor ax, ax
.d:
    test cx, cx
    jz .scale
    mov bl, [si]
    cmp bl, '0'
    jb .scale
    cmp bl, '9'
    ja .scale
    sub bl, '0'
    xor bh, bh
    mov dx, 10
    mul dx
    add ax, bx
    cmp ax, 100
    jbe .dn
    mov ax, 100
.dn:
    inc si
    dec cx
    jmp .d
.scale:
    ; (ax * 31) / 100
    mov dx, 31
    mul dx
    mov bx, 100
    div bx
    pop dx
    pop bx
    ret

chan_tbl:
    dw 0x3130
    db "MASTER", 0
    dw 0x3332
    db "SB", 0
    dw 0x3534
    db "FM", 0
    dw 0x3736
    db "CDAUDIO", 0
    dw 0x003B
    db "SPKR", 0
    dw 0x0000

pfx_mixer: db "@EXO:MIXER ", 0

%include "exo_ata.inc"
