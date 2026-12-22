; Z:\CONFIG.COM — Native DOSBox CONFIG command for MiSTer eXoDOS / QEMU
; Handles real eXoDOS run.bat invocations like:
;   CONFIG -set "mididevice=mt32"
;   CONFIG -set "mididevice=fluidsynth"
;   CONFIG -set "mididevice=default"
;   CONFIG -set "sbtype=none" | "sbtype=sbpro2" | "sbtype=sb16"
;   CONFIG -set "cycles=..."
; Forwards full command to HPS via ATA 0xFA "@EXO:CONFIG ..." AND applies
; live local hardware register updates (SBPro mode, SB mute/unmute, sysctl cycles).
bits 16
org 0x100

start:
    ; Send to HPS / QEMU first (handles MT32-Pi Munt/FluidSynth live switch & logging)
    mov si, pfx_config
    call exo_send_psp_cmd

    ; Local hardware register checks on PSP tail
    ; Check for "sbtype=none" -> mute SB voice volume (mixer 0x32/0x33 = 0)
    mov si, str_sbnone
    call find_ci_in_psp
    jc .chk_sbpro
    mov al, 0x32
    mov ah, 0x00
    call sb_mix_wr
    mov al, 0x33
    mov ah, 0x00
    call sb_mix_wr
    jmp .chk_cycles

.chk_sbpro:
    ; Check for "sbtype=sbpro" -> set sbp bit (bit 7) on mixer 0x80
    mov si, str_sbpro
    call find_ci_in_psp
    jc .chk_sb16
    mov al, 0x80
    call sb_mix_rd
    or al, 0x80
    mov ah, al
    mov al, 0x80
    call sb_mix_wr
    jmp .chk_cycles

.chk_sb16:
    mov si, str_sb16
    call find_ci_in_psp
    jc .chk_cycles
    mov al, 0x80
    call sb_mix_rd
    and al, 0x7F
    mov ah, al
    mov al, 0x80
    call sb_mix_wr
    mov al, 0x32
    mov ah, 0xF8
    call sb_mix_wr
    mov al, 0x33
    mov ah, 0xF8
    call sb_mix_wr

.chk_cycles:
    ; Check for "cycles=" and program z486 sysctl 8888h if found
    mov si, str_cycles
    call find_ci_in_psp
    jc .done
    ; DI points right after "cycles=" inside PSP
    call apply_cycles_at_di

.done:
    mov ax, 0x4C00
    int 0x21

; Write AH to SB16 mixer register AL (ports 224h/225h)
sb_mix_wr:
    push dx
    mov dx, 0x224
    out dx, al
    inc dx
    mov al, ah
    out dx, al
    pop dx
    ret

; Read SB16 mixer register AL -> AL
sb_mix_rd:
    push dx
    mov dx, 0x224
    out dx, al
    inc dx
    in al, dx
    pop dx
    ret

; Case-insensitive substring search of NUL-terminated SI in PSP tail [81h..81h+len]
; Returns CF=0 and DI=pointer right after match, or CF=1 if not found
find_ci_in_psp:
    push bx
    push cx
    push dx
    xor cx, cx
    mov cl, [0x80]
    mov bx, 0x81
    add cx, bx          ; CX = end of PSP tail
.outer:
    cmp bx, cx
    jae .not_found
    push si
    mov di, bx
.inner:
    lodsb
    test al, al
    jz .found
    cmp di, cx
    jae .mismatch
    mov dl, [di]
    ; lowercase both
    cmp al, 'A'
    jb .a_ok
    cmp al, 'Z'
    ja .a_ok
    add al, 32
.a_ok:
    cmp dl, 'A'
    jb .d_ok
    cmp dl, 'Z'
    ja .d_ok
    add dl, 32
.d_ok:
    cmp al, dl
    jne .mismatch
    inc di
    jmp .inner
.mismatch:
    pop si
    inc bx
    jmp .outer
.found:
    pop si
    clc
    pop dx
    pop cx
    pop bx
    ret
.not_found:
    stc
    pop dx
    pop cx
    pop bx
    ret

; Parse cycles value at DI (e.g. "fixed 3000" or "max" or "12000") -> write 8888h/8889h
apply_cycles_at_di:
    push ax
    push bx
    push cx
    push dx
    xor cx, cx
    mov cl, [0x80]
    add cx, 0x81
.skip:
    cmp di, cx
    jae .ret
    mov al, [di]
    cmp al, ' '
    je .snext
    cmp al, '"'
    je .ret
    cmp al, 0x0D
    je .ret
    cmp al, '0'
    jb .word
    cmp al, '9'
    ja .word
    xor bx, bx
.num:
    cmp di, cx
    jae .map
    mov al, [di]
    cmp al, '0'
    jb .map
    cmp al, '9'
    ja .map
    sub al, '0'
    xor ah, ah
    cmp bx, 6500
    jae .sat
    push ax
    mov ax, bx
    mov dx, 10
    mul dx
    mov bx, ax
    pop ax
    add bx, ax
    jmp .nnext
.sat:
    mov bx, 65000
.nnext:
    inc di
    jmp .num
.map:
    mov al, 0x80
    cmp bx, 40000
    jae .wr
    mov al, 0x83
    cmp bx, 20000
    jae .wr
    mov al, 0x82
    cmp bx, 10000
    jae .wr
    mov al, 0x81
    cmp bx, 5000
    jae .wr
    mov al, 0x84
    cmp bx, 2500
    jae .wr
    mov al, 0x85
    cmp bx, 1200
    jae .wr
    mov al, 0x86
    cmp bx, 600
    jae .wr
    mov al, 0x87
    jmp .wr
.word:
    and al, 0xDF
    cmp al, 'M'
    je .full
    cmp al, 'A'
    je .full
    ; Skip non-numeric word like "fixed"
.skw:
    cmp di, cx
    jae .ret
    mov al, [di]
    cmp al, ' '
    je .skip
    cmp al, '"'
    je .ret
    inc di
    jmp .skw
.full:
    mov al, 0x80
.wr:
    mov dx, 0x8888
    out dx, al
    inc dx
    mov al, 0xA1
    out dx, al
    jmp .ret
.snext:
    inc di
    jmp .skip
.ret:
    pop dx
    pop cx
    pop bx
    pop ax
    ret

pfx_config: db "@EXO:CONFIG ", 0
str_sbnone: db "sbtype=none", 0
str_sbpro:  db "sbtype=sbpro", 0
str_sb16:   db "sbtype=sb16", 0
str_cycles: db "cycles=", 0

%include "exo_ata.inc"
