; Z:\VER.COM — Native DOSBox VER command (supports "VER SET <major> <minor>")
; Installs a tiny (< 160 byte) real-mode TSR hooking INT 21h AH=30h and AX=3306h
; so DOS version checks see the requested version. Repeat calls update in-place.
bits 16
org 0x100

start:
    jmp main_init

; --- Resident TSR section (must stay at top of .COM!) ---
old_int21:  dd 0
fake_maj:   db 5
fake_min:   db 0

new_int21:
    ; Multiplex probe: AX=30EDh, BX=4558h ('EX') -> return AX=4F4Bh ('OK'), ES=CS
    cmp ax, 0x30ED
    jne .chk_30
    cmp bx, 0x4558
    jne .chk_30
    mov ax, 0x4F4B
    push cs
    pop es
    iret

.chk_30:
    cmp ah, 0x30
    je .do_30
    cmp ax, 0x3306
    je .do_3306
    jmp far [cs:old_int21]

.do_30:
    ; Call original INT 21h AH=30h first to preserve BH/BL/CX, then patch AL/AH
    ; UNLESS the caller is MS-DOS 7.1's own COMMAND.COM / SUBST / MSCDEX / MEM!
    pushf
    call far [cs:old_int21]
    call is_dos7_system_prog
    jc .skip_spoof
    mov al, [cs:fake_maj]
    mov ah, [cs:fake_min]
.skip_spoof:
    iret

.do_3306:
    pushf
    call far [cs:old_int21]
    call is_dos7_system_prog
    jc .skip_spoof
    mov bl, [cs:fake_maj]
    mov bh, [cs:fake_min]
    iret

; Returns CF=1 if current PSP's MCB name is COMMAND / SUBST / MSCDEX / MEM / ATTRIB / XCOPY
is_dos7_system_prog:
    push ax
    push bx
    push es
    mov ah, 0x51                ; Get current PSP -> BX (safe inside INT 21h)
    pushf
    call far [cs:old_int21]
    test bx, bx
    jz .not_sys
    dec bx
    mov es, bx
    cmp word [es:8], 'CO'       ; "COMMAND" -> byte[8]='C', byte[9]='O'
    jne .chk_sub
    cmp word [es:10], 'MM'
    je .is_sys
.chk_sub:
    cmp word [es:8], 'SU'       ; "SUBST"
    jne .chk_msc
    cmp word [es:10], 'BS'
    je .is_sys
.chk_msc:
    cmp word [es:8], 'MS'       ; "MSCDEX"
    jne .chk_mem
    cmp word [es:10], 'CD'
    je .is_sys
.chk_mem:
    cmp word [es:8], 'ME'       ; "MEM\0"
    jne .not_sys
    cmp word [es:10], 0x004D
    je .is_sys
.not_sys:
    pop es
    pop bx
    pop ax
    clc
    ret
.is_sys:
    pop es
    pop bx
    pop ax
    stc
    ret

tsr_end:

; --- Transient initialization code ---
main_init:
    xor cx, cx
    mov cl, [0x80]
    mov si, 0x81

    call skip_ws
    test cx, cx
    jz .print_ver

    ; Check for "SET" (case-insensitive)
    cmp cx, 3
    jb .print_ver
    mov al, [si]
    and al, 0xDF
    cmp al, 'S'
    jne .print_ver
    mov al, [si+1]
    and al, 0xDF
    cmp al, 'E'
    jne .print_ver
    mov al, [si+2]
    and al, 0xDF
    cmp al, 'T'
    jne .print_ver
    add si, 3
    sub cx, 3

    call skip_ws
    call parse_u8
    mov [new_maj], al
    call skip_ws
    ; Support both "ver set 5 0" and "ver set 6.22"
    test cx, cx
    jz .got_vals
    cmp byte [si], '.'
    jne .parse_min
    inc si
    dec cx
.parse_min:
    call parse_u8
    mov [new_min], al

.got_vals:
    ; Probe if already installed
    mov ax, 0x30ED
    mov bx, 0x4558
    int 0x21
    cmp ax, 0x4F4B
    jne .install_tsr
    ; Update existing TSR in-place via ES
    mov al, [new_maj]
    mov [es:fake_maj], al
    mov al, [new_min]
    mov [es:fake_min], al
    mov ax, 0x4C00
    int 0x21

.install_tsr:
    mov al, [new_maj]
    mov [fake_maj], al
    mov al, [new_min]
    mov [fake_min], al

    ; Save old INT 21h vector
    mov ax, 0x3521
    int 0x21
    mov [old_int21], bx
    mov [old_int21 + 2], es

    ; Install our handler
    mov ax, 0x2521
    mov dx, new_int21
    int 0x21

    ; Free environment block
    mov ax, [0x2C]
    test ax, ax
    jz .stay
    mov es, ax
    mov ah, 0x49
    int 0x21
.stay:
    mov dx, tsr_end + 15
    shr dx, 4
    mov ax, 0x3100
    int 0x21

.print_ver:
    mov dx, msg_ver
    mov ah, 0x09
    int 0x21
    mov ax, 0x4C00
    int 0x21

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

parse_u8:
    xor ax, ax
.d:
    test cx, cx
    jz .r
    mov bl, [si]
    cmp bl, '0'
    jb .r
    cmp bl, '9'
    ja .r
    sub bl, '0'
    mov bh, 10
    mul bh
    add al, bl
    inc si
    dec cx
    jmp .d
.r:
    ret

new_maj: db 5
new_min: db 0
msg_ver: db "MS-DOS (eXoDOS Native z486)", 13, 10, "$"
