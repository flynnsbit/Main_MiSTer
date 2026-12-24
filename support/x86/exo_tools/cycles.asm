; Z:\CYCLES.COM — Native DOSBox CYCLES speed controller for MiSTer z486 & QEMU
; Programs z486 sysctl.sv (I/O ports 8888h / 8889h) AND notifies HPS via @EXO:CYCLES.
;
; z486 sysctl speed_sel (bit 7 = 1 overrides OSD):
;   0 = Full (85 MHz)  | cycles >= 40000, max, auto
;   3 = 56 MHz         | 20000..39999
;   2 = 30 MHz         | 10000..19999
;   1 = 15 MHz         | 5000..9999
;   4 = 6 MHz          | 2500..4999
;   5 = 5 MHz          | 1200..2499
;   6 = 4 MHz          | 600..1199
;   7 = 3 MHz          | 1..599 (8088 speed)
bits 16
org 0x100

start:
    ; Parse first meaningful token (skip "fixed", "limit", "=", spaces)
    xor cx, cx
    mov cl, [0x80]
    mov si, 0x81
    xor bx, bx          ; parsed number (32-bit in DX:AX, keep 16-bit saturating in BX)
    mov byte [saw_num], 0
    mov byte [speed_val], 0x80 ; default Full

.parse_loop:
    test cx, cx
    jz .apply
    mov al, [si]
    cmp al, ' '
    je .next_ch
    cmp al, 9
    je .next_ch
    cmp al, '='
    je .next_ch
    cmp al, '"'
    je .next_ch
    cmp al, 0x0D
    je .apply

    ; Digit?
    cmp al, '0'
    jb .chk_word
    cmp al, '9'
    ja .chk_word

    ; Parse decimal integer (saturating at 65000)
    xor bx, bx
.dig_loop:
    test cx, cx
    jz .num_done
    mov al, [si]
    cmp al, '0'
    jb .num_done
    cmp al, '9'
    ja .num_done
    sub al, '0'
    xor ah, ah
    cmp bx, 6500
    jae .sat_num
    push ax
    mov ax, bx
    mov dx, 10
    mul dx
    mov bx, ax
    pop ax
    add bx, ax
    jmp .dig_next
.sat_num:
    mov bx, 65000
.dig_next:
    inc si
    dec cx
    jmp .dig_loop

.num_done:
    mov byte [saw_num], 1
    ; Map BX to z486 speed_sel
    ; Note: DOSBox 3000..4999 cycles (~3-5 MIPS) maps to 15 MHz 486SX, not 6 MHz 286,
    ; so 32-bit DOS/4GW games with cycles=4000 (e.g. Theme Park, Pirates! Gold) stay brisk.
    cmp bx, 40000
    jae .s_full
    cmp bx, 20000
    jae .s_56
    cmp bx, 10000
    jae .s_30
    cmp bx, 3000
    jae .s_15
    cmp bx, 1500
    jae .s_6
    cmp bx, 800
    jae .s_5
    cmp bx, 400
    jae .s_4
    mov byte [speed_val], 0x87  ; 3 MHz
    jmp .apply
.s_4:    mov byte [speed_val], 0x86
    jmp .apply
.s_5:    mov byte [speed_val], 0x85
    jmp .apply
.s_6:    mov byte [speed_val], 0x84
    jmp .apply
.s_15:   mov byte [speed_val], 0x81
    jmp .apply
.s_30:   mov byte [speed_val], 0x82
    jmp .apply
.s_56:   mov byte [speed_val], 0x83
    jmp .apply
.s_full: mov byte [speed_val], 0x80
    jmp .apply

.chk_word:
    ; Check "max" or "auto"
    mov al, [si]
    and al, 0xDF
    cmp al, 'M'
    je .is_max
    cmp al, 'A'
    je .is_max
    ; Otherwise skip token (e.g. "fixed", "limit")
.skip_tok:
    test cx, cx
    jz .apply
    mov al, [si]
    cmp al, ' '
    je .parse_loop
    cmp al, 9
    je .parse_loop
    cmp al, '='
    je .parse_loop
    inc si
    dec cx
    jmp .skip_tok

.is_max:
    mov byte [speed_val], 0x80
    jmp .apply

.next_ch:
    inc si
    dec cx
    jmp .parse_loop

.apply:
    ; Write to z486 sysctl (8888h = pending_control, 8889h = 0xA1 commit)
    mov dx, 0x8888
    mov al, [speed_val]
    out dx, al
    inc dx
    mov al, 0xA1
    out dx, al

    ; Also notify HPS / QEMU sandbox
    mov si, pfx_cycles
    call exo_send_psp_cmd

    mov ax, 0x4C00
    int 0x21

saw_num:    db 0
speed_val:  db 0x80
pfx_cycles: db "@EXO:CYCLES ", 0

%include "exo_ata.inc"
