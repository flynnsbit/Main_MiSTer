; =============================================================================
; Z:\CHOICE.COM - Version-Independent DOSBox/MS-DOS CHOICE Command
;
; MS-DOS 7.1's built-in CHOICE.EXE refuses to run with "Incorrect MS-DOS
; version" whenever a game's dosbox.conf sets `ver=5.0` (e.g. Psi-5 Trading
; Company). This tiny (~400 byte) .COM has ZERO DOS version checks and
; implements full DOSBox / MS-DOS CHOICE syntax:
;   CHOICE [/C[:]keys] [/N] [/S] [/T[:]c,nn] [prompt text]
; Returns 1-based index of matched choice in ERRORLEVEL (255 on Ctrl+C).
; =============================================================================
        BITS 16
        ORG 0x100

start:
        cld
        ; Defaults: keys = "YN", no /N, case-insensitive, no timeout
        mov     byte [keys_buf], 'Y'
        mov     byte [keys_buf + 1], 'N'
        mov     byte [keys_len], 2
        mov     byte [opt_n], 0
        mov     byte [opt_s], 0
        mov     byte [opt_t], 0
        mov     byte [t_char], 0
        mov     word [t_secs], 0
        mov     word [prompt_len], 0

        xor     cx, cx
        mov     cl, [0x80]
        mov     si, 0x81

.parse_loop:
        call    skip_ws
        test    cx, cx
        jz      .parse_done
        mov     al, [si]
        cmp     al, 0x0D
        je      .parse_done
        cmp     al, '/'
        je      .is_sw
        cmp     al, '-'
        je      .is_sw
        jmp     .parse_prompt

.is_sw:
        inc     si
        dec     cx
        test    cx, cx
        jz      .parse_done
        mov     al, [si]
        inc     si
        dec     cx
        call    to_upper
        cmp     al, 'N'
        je      .sw_n
        cmp     al, 'S'
        je      .sw_s
        cmp     al, 'C'
        je      .sw_c
        cmp     al, 'T'
        je      .sw_t
        jmp     .parse_loop

.sw_n:
        mov     byte [opt_n], 1
        jmp     .parse_loop

.sw_s:
        mov     byte [opt_s], 1
        jmp     .parse_loop

.sw_c:
        test    cx, cx
        jz      .parse_loop
        cmp     byte [si], ':'
        jne     .sw_c_read
        inc     si
        dec     cx
.sw_c_read:
        mov     di, keys_buf
        xor     bx, bx
.sw_c_lp:
        test    cx, cx
        jz      .sw_c_end
        mov     al, [si]
        cmp     al, ' '
        je      .sw_c_end
        cmp     al, 9
        je      .sw_c_end
        cmp     al, 0x0D
        je      .sw_c_end
        cmp     al, '/'
        je      .sw_c_end
        cmp     bx, 63
        jae     .sw_c_skip
        stosb
        inc     bx
.sw_c_skip:
        inc     si
        dec     cx
        jmp     .sw_c_lp
.sw_c_end:
        test    bx, bx
        jz      .parse_loop
        mov     [keys_len], bl
        jmp     .parse_loop

.sw_t:
        test    cx, cx
        jz      .parse_loop
        cmp     byte [si], ':'
        jne     .sw_t_ch
        inc     si
        dec     cx
.sw_t_ch:
        test    cx, cx
        jz      .parse_loop
        mov     al, [si]
        mov     [t_char], al
        inc     si
        dec     cx
        test    cx, cx
        jz      .parse_loop
        cmp     byte [si], ','
        jne     .sw_t_num
        inc     si
        dec     cx
.sw_t_num:
        xor     ax, ax
.sw_t_dlp:
        test    cx, cx
        jz      .sw_t_done
        mov     bl, [si]
        cmp     bl, '0'
        jb      .sw_t_done
        cmp     bl, '9'
        ja      .sw_t_done
        sub     bl, '0'
        xor     bh, bh
        mov     dx, 10
        mul     dx
        add     ax, bx
        inc     si
        dec     cx
        jmp     .sw_t_dlp
.sw_t_done:
        mov     [t_secs], ax
        mov     byte [opt_t], 1
        jmp     .parse_loop

.parse_prompt:
        ; Copy remaining text (stripping outer quotes if quoted)
        mov     di, prompt_buf
        xor     bx, bx
        cmp     byte [si], '"'
        jne     .pr_lp
        inc     si
        dec     cx
.pr_qlp:
        test    cx, cx
        jz      .pr_end
        mov     al, [si]
        cmp     al, 0x0D
        je      .pr_end
        cmp     al, '"'
        je      .pr_qdone
        cmp     bx, 126
        jae     .pr_qskip
        stosb
        inc     bx
.pr_qskip:
        inc     si
        dec     cx
        jmp     .pr_qlp
.pr_qdone:
        inc     si
        dec     cx
        jmp     .pr_end

.pr_lp:
        test    cx, cx
        jz      .pr_end
        mov     al, [si]
        cmp     al, 0x0D
        je      .pr_end
        cmp     bx, 126
        jae     .pr_skip
        stosb
        inc     bx
.pr_skip:
        inc     si
        dec     cx
        jmp     .pr_lp
.pr_end:
        ; Trim trailing spaces from prompt
.pr_trim:
        test    bx, bx
        jz      .pr_store
        cmp     byte [prompt_buf + bx - 1], ' '
        jne     .pr_store
        dec     bx
        jmp     .pr_trim
.pr_store:
        mov     [prompt_len], bx

.parse_done:
        ; Print prompt text if any
        mov     cx, [prompt_len]
        test    cx, cx
        jz      .maybe_brackets
        mov     si, prompt_buf
.out_pr:
        lodsb
        call    put_ch
        loop    .out_pr

.maybe_brackets:
        cmp     byte [opt_n], 0
        jne     .wait_setup
        mov     al, '['
        call    put_ch
        xor     cx, cx
        mov     cl, [keys_len]
        mov     si, keys_buf
.out_k:
        lodsb
        cmp     byte [opt_s], 0
        jne     .out_k_raw
        call    to_upper
.out_k_raw:
        call    put_ch
        dec     cx
        jz      .out_k_done
        mov     al, ','
        call    put_ch
        jmp     .out_k
.out_k_done:
        mov     al, ']'
        call    put_ch
        mov     al, '?'
        call    put_ch

.wait_setup:
        ; Compute timeout deadline in BIOS ticks (0040:006Ch) if /T specified
        cmp     byte [opt_t], 0
        je      .wait_key
        mov     ax, [t_secs]
        mov     bx, 18
        mul     bx
        mov     [t_rem], ax
        xor     ax, ax
        mov     es, ax
        mov     ax, [es:0x046C]
        mov     [t_last], ax

.wait_key:
        cmp     byte [opt_t], 0
        je      .blocking_read
        mov     ah, 0x01                ; poll keyboard
        int     0x16
        jnz     .blocking_read
        xor     ax, ax
        mov     es, ax
        mov     ax, [es:0x046C]
        cmp     ax, [t_last]
        je      .wait_key
        mov     [t_last], ax
        cmp     word [t_rem], 0
        je      .timeout_hit
        dec     word [t_rem]
        jmp     .wait_key

.timeout_hit:
        mov     al, [t_char]
        jmp     .check_match

.blocking_read:
        mov     ah, 0x00
        int     0x16
        cmp     al, 0x03                ; Ctrl+C -> exit 255
        je      .ctrl_c
        test    al, al                  ; extended key (arrow/Fn) -> ignore
        jz      .wait_key

.check_match:
        mov     bl, al
        cmp     byte [opt_s], 0
        jne     .do_scan
        call    to_upper
        mov     bl, al
.do_scan:
        xor     cx, cx
        mov     cl, [keys_len]
        mov     si, keys_buf
        mov     dx, 1                   ; 1-based ERRORLEVEL
.scan_lp:
        lodsb
        cmp     byte [opt_s], 0
        jne     .scan_cmp
        call    to_upper
.scan_cmp:
        cmp     al, bl
        je      .matched
        inc     dx
        loop    .scan_lp
        jmp     .wait_key

.matched:
        mov     al, bl
        call    put_ch
        mov     al, 13
        call    put_ch
        mov     al, 10
        call    put_ch
        mov     al, dl
        mov     ah, 0x4C
        int     0x21

.ctrl_c:
        mov     ax, 0x4CFF
        int     0x21

; Helpers
skip_ws:
        test    cx, cx
        jz      .r
        mov     al, [si]
        cmp     al, ' '
        je      .n
        cmp     al, 9
        je      .n
        ret
.n:
        inc     si
        dec     cx
        jmp     skip_ws
.r:
        ret

to_upper:
        cmp     al, 'a'
        jb      .done
        cmp     al, 'z'
        ja      .done
        and     al, 0xDF
.done:
        ret

put_ch:
        push    dx
        push    ax
        mov     dl, al
        mov     ah, 0x02
        int     0x21
        pop     ax
        pop     dx
        ret

opt_n:      db 0
opt_s:      db 0
opt_t:      db 0
t_char:     db 0
t_secs:     dw 0
t_rem:      dw 0
t_last:     dw 0
keys_len:   db 0
keys_buf:   times 64 db 0
prompt_len: dw 0
prompt_buf: times 128 db 0
