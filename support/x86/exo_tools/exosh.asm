; =============================================================================
; Z:\EXOSH.COM - DOSBox Shell Compatibility TSR for Real MS-DOS 7.1 COMMAND.COM
;
; Hooks MS-DOS's official Installable Command interface (INT 2Fh AX=AE00h) so
; untouched eXoDOS run.bat scripts that use DOSBox-specific shell syntax run
; natively on MS-DOS 7.1 COMMAND.COM without modifying any game batch files:
;
;   1. COPY destination trailing backslash normalization:
;      DOSBox accepts `copy .\gus\*.* .\` and `copy .\sb16\*.* ..\` and
;      `copy foo.cfg sub\`, whereas MS-DOS 7.1 COMMAND.COM fails with
;      "Invalid directory" on any destination directory ending in `\`
;      (other than root `\` or `X:\`).
;      EXOSH strips the trailing `\` in COMMAND.COM's line buffer before
;      COMMAND.COM executes its internal COPY (returning AL=00h).
;
; Footprint: ~400 bytes resident (loads into UMB with `LH Z:\EXOSH.COM`).
; =============================================================================
        BITS 16
        ORG 0x100

start:
        jmp     install

; -----------------------------------------------------------------------------
; Resident data & INT 2Fh handler
; -----------------------------------------------------------------------------
sig:            db "EXOSH1"
old_2f_off:     dw 0
old_2f_seg:     dw 0

int2f_handler:
        cmp     ax, 0xAE00
        jne     .chain
        cmp     dx, 0xFFFF
        jne     .chain

        ; DS:BX = Pascal-counted uppercase command name: [BX]=len, [BX+1..]=name
        ; DS:SI = command line buffer: [SI]=max, [SI+1]=len, [SI+2..]=text + CR
        push    ax
        push    bx
        push    cx
        push    dx
        push    di
        push    si

        ; Check if command name is "COPY" (len == 4)
        cmp     byte [bx], 4
        jne     .done_ok
        cmp     word [bx+1], 'CO'
        jne     .done_ok
        cmp     word [bx+3], 'PY'
        jne     .done_ok

        ; Inspect command line at DS:SI+2, length = CL = [SI+1]
        xor     cx, cx
        mov     cl, [si+1]
        cmp     cl, 6
        jb      .done_ok

        ; Point DI at last character of command line: SI + 2 + CX - 1
        mov     di, si
        add     di, 2
        add     di, cx
        dec     di

        ; Skip trailing spaces / tabs / quotes
.trim_tail:
        cmp     di, si
        jbe     .done_ok
        mov     al, [di]
        cmp     al, ' '
        je      .trim_dec
        cmp     al, 9
        je      .trim_dec
        cmp     al, 0x0D
        je      .trim_dec
        cmp     al, '"'
        je      .trim_dec
        jmp     .check_slash
.trim_dec:
        dec     di
        jmp     .trim_tail

.check_slash:
        ; Must end with '\'
        cmp     al, '\'
        jne     .done_ok

        ; Check preceding character (DI - 1)
        lea     dx, [si+2]
        cmp     di, dx
        jbe     .done_ok
        mov     al, [di-1]
        ; Do NOT strip if it's root "\" (preceded by space/tab/quote) or "X:\" (preceded by ':')
        cmp     al, ':'
        je      .done_ok
        cmp     al, ' '
        je      .done_ok
        cmp     al, 9
        je      .done_ok
        cmp     al, '"'
        je      .done_ok

        ; Ensure we are on a destination token (there must be at least one whitespace
        ; separator earlier between the source arg and this destination arg, after "COPY ")
        ; Count space->nonspace transitions from SI+2 to DI
        push    si
        push    cx
        lea     bx, [si+2]
        xor     dl, dl                  ; transition count
        mov     dh, 1                   ; prev_was_space = 1
.cnt_loop:
        cmp     bx, di
        ja      .cnt_done
        mov     al, [bx]
        cmp     al, ' '
        je      .is_sp
        cmp     al, 9
        je      .is_sp
        cmp     dh, 1
        jne     .not_new
        inc     dl
        mov     dh, 0
.not_new:
        inc     bx
        jmp     .cnt_loop
.is_sp:
        mov     dh, 1
        inc     bx
        jmp     .cnt_loop
.cnt_done:
        pop     cx
        pop     si
        ; Need >= 3 tokens: COPY <src> <dst> (switches like /Y make it >= 4)
        cmp     dl, 3
        jb      .done_ok

        ; Delete the trailing '\' at [DI] by shifting bytes [DI+1 .. SI+2+CX] left by 1
        ; (this also pulls the terminating 0Dh left by 1)
        mov     bx, si
        add     bx, 2
        add     bx, cx                  ; BX points to the CR byte
.shift_loop:
        mov     al, [di+1]
        mov     [di], al
        inc     di
        cmp     di, bx
        jbe     .shift_loop
        dec     byte [si+1]

.done_ok:
        pop     si
        pop     di
        pop     dx
        pop     cx
        pop     bx
        pop     ax

.chain:
        jmp     far [cs:old_2f_off]

resident_end:

; -----------------------------------------------------------------------------
; Transient installer
; -----------------------------------------------------------------------------
install:
        ; Check if already installed (don't double-hook)
        mov     ax, 0x352F
        int     0x21                    ; ES:BX = current INT 2Fh handler
        mov     si, sig
        mov     di, sig
        mov     cx, 6
        cld
        repe    cmpsb
        je      .already

        mov     [old_2f_off], bx
        mov     [old_2f_seg], es

        ; Hook INT 2Fh
        mov     dx, int2f_handler
        mov     ax, 0x252F
        int     0x21

        ; Free environment block to minimize resident footprint
        mov     es, [0x2C]
        mov     ah, 0x49
        int     0x21

        ; Terminate and stay resident
        mov     dx, (resident_end - start + 0x100 + 15) >> 4
        mov     ax, 0x3100
        int     0x21

.already:
        mov     ax, 0x4C00
        int     0x21
