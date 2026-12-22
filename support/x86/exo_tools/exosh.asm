; =============================================================================
; Z:\EXOSH.COM - DOSBox Shell Compatibility TSR for Real MS-DOS 7.1 COMMAND.COM
;
; Hooks MS-DOS's official Installable Command interface (INT 2Fh AX=AE00h/AE01h)
; so untouched eXoDOS run.bat scripts using DOSBox-specific shell syntax run
; natively on MS-DOS 7.1 COMMAND.COM without modifying any game batch files:
;
;   1. COPY destination with trailing backslash (`copy .\russell\russell.dat .\`,
;      `copy .\gus\*.* .\`, `copy .\sb16\*.* ..\`, `copy /y foo.cfg sub\`):
;      MS-DOS 7.1 COMMAND.COM's built-in COPY parser rejects any non-root
;      destination ending in `\` (and `.\` in FAT root C:\) with
;      "Invalid directory". EXOSH claims ONLY those COPY calls via AE00h
;      (leaving all normal COPY invocations to native COMMAND.COM) and executes
;      them directly via standard DOS INT 21h FindFirst/FindNext/Open/Create/
;      Read/Write/Close in AE01h, setting [DS:SI]=0 on completion.
;
;   2. CD / CHDIR with trailing backslash (`cd sub\`, `cd ..\`, `cd .\`):
;      Strips the trailing `\` and invokes INT 21h AH=3Bh (treating `.\` as a
;      no-op success even in FAT root C:\).
;
; Footprint: ~3.1 KB resident (loads into UMB with `LH Z:\EXOSH.COM`, 0 bytes
; conventional RAM).
; =============================================================================
        BITS 16
        ORG 0x100

start:
        jmp     install

; -----------------------------------------------------------------------------
; Resident data
; -----------------------------------------------------------------------------
sig:            db "EXOSH3"
old_2f_off:     dw 0
old_2f_seg:     dw 0

mode_flag:      db 0                    ; 1 = COPY, 2 = CD/CHDIR
src_dir_len:    dw 0
old_dta_off:    dw 0
old_dta_seg:    dw 0
src_handle:     dw 0
dst_handle:     dw 0
file_time:      dw 0
file_date:      dw 0

src_spec:       times 128 db 0
dst_dir:        times 128 db 0
src_full:       times 128 db 0
dst_full:       times 128 db 0
my_dta:         times 64  db 0
copy_buf:       times 2048 db 0

; -----------------------------------------------------------------------------
; Helper: Parse DS:BX command line into cs:src_spec & cs:dst_dir
; Input:  DS:SI = Pascal command name, DS:BX = command line
; Output: CF=1 if this is a COPY or CD/CHDIR with trailing '\' that EXOSH
;         should handle (sets cs:mode_flag = 1 or 2, fills cs:src_spec / cs:dst_dir).
;         CF=0 if native COMMAND.COM should handle it.
; Preserves DS, SI, BX.
; -----------------------------------------------------------------------------
parse_cmd:
        push    ax
        push    bx
        push    cx
        push    dx
        push    si
        push    di
        push    es

        cld
        push    cs
        pop     es

        ; Check command name at DS:SI
        mov     byte [cs:mode_flag], 0
        mov     al, [si]
        cmp     al, 4
        je      .chk_copy
        cmp     al, 2
        je      .chk_cd
        cmp     al, 5
        je      .chk_chdir
        jmp     .no_match

.chk_copy:
        cmp     word [si+1], 'CO'
        jne     .no_match
        cmp     word [si+3], 'PY'
        jne     .no_match
        mov     byte [cs:mode_flag], 1
        jmp     .got_cmd

.chk_cd:
        cmp     word [si+1], 'CD'
        jne     .no_match
        mov     byte [cs:mode_flag], 2
        jmp     .got_cmd

.chk_chdir:
        cmp     word [si+1], 'CH'
        jne     .no_match
        cmp     word [si+3], 'DI'
        jne     .no_match
        cmp     byte [si+5], 'R'
        jne     .no_match
        mov     byte [cs:mode_flag], 2

.got_cmd:
        ; Point SI at start of command line text in DS:BX.
        ; MS-DOS 7.1: text starts directly at BX+0 ([BX] < 0x7E).
        ; MS-DOS 3.3-6.22: [BX]=max (>=0x7E), [BX+1]=len, text at BX+2.
        mov     si, bx
        cmp     byte [si], 0x7E
        jb      .skip_cmd_tok
        add     si, 2

.skip_cmd_tok:
        ; Skip leading spaces/tabs
        call    skip_ws
        ; Skip command token itself (COPY / CD / CHDIR)
.sk_cmd:
        mov     al, [si]
        cmp     al, 0x0D
        je      .no_match
        cmp     al, 0
        je      .no_match
        cmp     al, ' '
        je      .after_cmd
        cmp     al, 9
        je      .after_cmd
        cmp     al, '/'
        je      .after_cmd
        inc     si
        jmp     .sk_cmd

.after_cmd:
        cmp     byte [cs:mode_flag], 2
        je      .parse_cd_arg

        ; --- Parse COPY arguments: skip /switches, collect arg1 (src) and arg2 (dst) ---
        mov     byte [cs:src_spec], 0
        mov     byte [cs:dst_dir], 0
        xor     dx, dx                  ; DL = non-switch arg count (0, 1, 2)

.next_copy_tok:
        call    skip_ws
        mov     al, [si]
        cmp     al, 0x0D
        je      .copy_tokens_done
        cmp     al, 0
        je      .copy_tokens_done
        cmp     al, '/'
        je      .skip_switch

        inc     dl
        cmp     dl, 1
        je      .read_src
        cmp     dl, 2
        je      .read_dst
        ; More than 2 non-switch args -> let native COPY handle it
        jmp     .no_match

.skip_switch:
        inc     si
.sk_sw:
        mov     al, [si]
        cmp     al, 0x0D
        je      .copy_tokens_done
        cmp     al, 0
        je      .copy_tokens_done
        cmp     al, ' '
        je      .next_copy_tok
        cmp     al, 9
        je      .next_copy_tok
        cmp     al, '/'
        je      .skip_switch
        inc     si
        jmp     .sk_sw

.read_src:
        mov     di, src_spec
        call    copy_token
        ; If src contains '+' (concatenation), let native COPY handle it
        mov     di, src_spec
.chk_plus:
        mov     al, [cs:di]
        test    al, al
        jz      .next_copy_tok
        cmp     al, '+'
        je      .no_match
        inc     di
        jmp     .chk_plus

.read_dst:
        mov     di, dst_dir
        call    copy_token
        jmp     .next_copy_tok

.copy_tokens_done:
        cmp     dl, 2
        jne     .no_match
        ; Check if dst_dir ends with '\' and is NOT "\" or "X:\"
        mov     di, dst_dir
        call    strip_trailing_bs_if_needed
        jnc     .no_match
        ; Normalize src_spec: strip leading ".\" if followed by more chars
        call    normalize_src_spec
        ; If dst_dir is literally "." (from ".\"), make it empty string "" (CWD)
        cmp     byte [cs:dst_dir], '.'
        jne     .yes_match
        cmp     byte [cs:dst_dir+1], 0
        jne     .yes_match
        mov     byte [cs:dst_dir], 0
        jmp     .yes_match

.parse_cd_arg:
        call    skip_ws
        mov     al, [si]
        cmp     al, 0x0D
        je      .no_match
        cmp     al, 0
        je      .no_match
        mov     di, dst_dir
        call    copy_token
        mov     di, dst_dir
        call    strip_trailing_bs_if_needed
        jnc     .no_match

.yes_match:
        pop     es
        pop     di
        pop     si
        pop     dx
        pop     cx
        pop     bx
        pop     ax
        stc
        ret

.no_match:
        pop     es
        pop     di
        pop     si
        pop     dx
        pop     cx
        pop     bx
        pop     ax
        clc
        ret

; Skip spaces and tabs at DS:SI
skip_ws:
        mov     al, [si]
        cmp     al, ' '
        je      .sw_inc
        cmp     al, 9
        je      .sw_inc
        ret
.sw_inc:
        inc     si
        jmp     skip_ws

; Copy one token (quoted or unquoted) from DS:SI into ES:DI (max 124 chars), NUL-terminated
copy_token:
        push    cx
        mov     cx, 124
        cmp     byte [si], '"'
        je      .quoted
.unq:
        mov     al, [si]
        cmp     al, 0x0D
        je      .ct_done
        cmp     al, 0
        je      .ct_done
        cmp     al, ' '
        je      .ct_done
        cmp     al, 9
        je      .ct_done
        cmp     al, '/'
        je      .ct_done
        stosb
        inc     si
        loop    .unq
        jmp     .ct_done
.quoted:
        inc     si                      ; skip opening '"'
.q_loop:
        mov     al, [si]
        cmp     al, 0x0D
        je      .ct_done
        cmp     al, 0
        je      .ct_done
        cmp     al, '"'
        je      .q_end
        stosb
        inc     si
        loop    .q_loop
        jmp     .ct_done
.q_end:
        inc     si                      ; skip closing '"'
.ct_done:
        mov     byte [es:di], 0
        pop     cx
        ret

; Check if NUL-terminated string at CS:DI ends with '\' and is not "\" or "X:\".
; If so, strip the trailing '\' in-place and return CF=1; else CF=0.
strip_trailing_bs_if_needed:
        push    ax
        push    bx
        mov     bx, di
.st_len:
        cmp     byte [cs:bx], 0
        je      .st_end
        inc     bx
        jmp     .st_len
.st_end:
        mov     ax, bx
        sub     ax, di                  ; AX = length
        cmp     ax, 2
        jb      .st_no                  ; length 0 or 1 ("\") -> don't touch
        dec     bx                      ; points to last char
        cmp     byte [cs:bx], '\'
        jne     .st_no
        cmp     byte [cs:bx-1], ':'
        je      .st_no                  ; "X:\" -> don't touch
        mov     byte [cs:bx], 0
        ; Also strip leading ".\" when followed by more characters (e.g. ".\sub" -> "sub")
        cmp     byte [cs:di], '.'
        jne     .st_yes
        cmp     byte [cs:di+1], '\'
        jne     .st_yes
        cmp     byte [cs:di+2], 0
        je      .st_yes
        push    si
        push    di
        mov     si, di
        add     si, 2
.st_shl:
        mov     al, [cs:si]
        mov     [cs:di], al
        inc     si
        inc     di
        test    al, al
        jnz     .st_shl
        pop     di
        pop     si
.st_yes:
        pop     bx
        pop     ax
        stc
        ret
.st_no:
        pop     bx
        pop     ax
        clc
        ret

; Strip leading ".\" from cs:src_spec (if followed by non-NUL) and compute cs:src_dir_len
normalize_src_spec:
        push    ax
        push    si
        push    di
        push    ds
        push    es
        push    cs
        pop     ds
        push    cs
        pop     es

        cmp     byte [src_spec], '.'
        jne     .calc_dir
        cmp     byte [src_spec+1], '\'
        jne     .calc_dir
        cmp     byte [src_spec+2], 0
        je      .calc_dir
        mov     si, src_spec + 2
        mov     di, src_spec
.shl:
        lodsb
        stosb
        test    al, al
        jnz     .shl

.calc_dir:
        ; Find byte count up to and including last '\' or ':' in src_spec
        mov     si, src_spec
        xor     di, di                  ; last sep offset + 1
        xor     ax, ax                  ; current offset
.scan:
        mov     ah, [si]
        test    ah, ah
        jz      .scan_done
        inc     al
        cmp     ah, '\'
        je      .mark
        cmp     ah, ':'
        jne     .next_c
.mark:
        xor     ah, ah
        mov     di, ax
.next_c:
        inc     si
        jmp     .scan
.scan_done:
        mov     [src_dir_len], di

        pop     es
        pop     ds
        pop     di
        pop     si
        pop     ax
        ret

; -----------------------------------------------------------------------------
; INT 2Fh AX=AE00h / AE01h handler
; -----------------------------------------------------------------------------
int2f_handler:
        cmp     dx, 0xFFFF
        jne     .chain
        cmp     ax, 0xAE00
        je      .do_ae00
        cmp     ax, 0xAE01
        je      .do_ae01
.chain:
        jmp     far [cs:old_2f_off]

.do_ae00:
        call    parse_cmd
        jnc     .chain
        mov     al, 0xFF
        iret

.do_ae01:
        ; Re-parse command (guaranteed to match since AE00h just returned 0xFF)
        call    parse_cmd
        jnc     .chain

        push    ax
        push    bx
        push    cx
        push    dx
        push    si
        push    di
        push    ds
        push    es

        ; Save caller's DS:SI so we can clear [DS:SI]=0 at the end
        push    ds
        push    si

        push    cs
        pop     ds
        push    cs
        pop     es
        cld

        cmp     byte [mode_flag], 2
        je      .exec_cd

        ; --- Execute COPY via standard DOS INT 21h ---
        ; Save caller's DTA
        mov     ah, 0x2F
        int     0x21
        mov     [old_dta_off], bx
        mov     [old_dta_seg], es
        push    cs
        pop     es

        ; Set our private DTA
        mov     dx, my_dta
        mov     ah, 0x1A
        int     0x21

        ; FindFirst matching src_spec (normal+R+H+S+A, no dirs/vol)
        mov     dx, src_spec
        mov     cx, 0x0027
        mov     ah, 0x4E
        int     0x21
        jc      .copy_done

.file_loop:
        ; Build src_full = src_spec[0..src_dir_len] + dta.filename
        mov     di, src_full
        mov     cx, [src_dir_len]
        test    cx, cx
        jz      .src_add_name
        mov     si, src_spec
        rep     movsb
.src_add_name:
        mov     si, my_dta + 0x1E
.s_cp:
        lodsb
        stosb
        test    al, al
        jnz     .s_cp

        ; Build dst_full = (dst_dir + '\' if dst_dir != "") + dta.filename
        mov     di, dst_full
        mov     si, dst_dir
        cmp     byte [si], 0
        je      .dst_add_name
.d_dir:
        lodsb
        test    al, al
        jz      .d_add_bs
        stosb
        jmp     .d_dir
.d_add_bs:
        mov     al, '\'
        stosb
.dst_add_name:
        mov     si, my_dta + 0x1E
.d_cp:
        lodsb
        stosb
        test    al, al
        jnz     .d_cp

        ; Open src_full read-only
        mov     dx, src_full
        mov     ax, 0x3D00
        int     0x21
        jc      .next_file
        mov     [src_handle], ax

        ; Save source timestamp
        mov     bx, ax
        mov     ax, 0x5700
        int     0x21
        mov     [file_time], cx
        mov     [file_date], dx

        ; Create/truncate dst_full
        mov     dx, dst_full
        xor     cx, cx
        mov     ah, 0x3C
        int     0x21
        jc      .close_src_only
        mov     [dst_handle], ax

        ; Copy loop (2048 bytes per chunk)
.rw_loop:
        mov     bx, [src_handle]
        mov     dx, copy_buf
        mov     cx, 2048
        mov     ah, 0x3F
        int     0x21
        jc      .close_both
        test    ax, ax
        jz      .copy_ts
        mov     cx, ax
        mov     bx, [dst_handle]
        mov     dx, copy_buf
        mov     ah, 0x40
        int     0x21
        jc      .close_both
        jmp     .rw_loop

.copy_ts:
        mov     bx, [dst_handle]
        mov     cx, [file_time]
        mov     dx, [file_date]
        mov     ax, 0x5701
        int     0x21

.close_both:
        mov     bx, [dst_handle]
        mov     ah, 0x3E
        int     0x21
.close_src_only:
        mov     bx, [src_handle]
        mov     ah, 0x3E
        int     0x21

.next_file:
        mov     ah, 0x4F
        int     0x21
        jnc     .file_loop

.copy_done:
        ; Restore caller's DTA
        push    ds
        mov     dx, [old_dta_off]
        mov     ds, [old_dta_seg]
        mov     ah, 0x1A
        int     0x21
        pop     ds
        jmp     .finish_ae01

.exec_cd:
        ; If dst_dir is literally "." -> no-op success (works in C:\ root!)
        cmp     byte [dst_dir], '.'
        jne     .do_chdir
        cmp     byte [dst_dir+1], 0
        je      .finish_ae01
.do_chdir:
        mov     dx, dst_dir
        mov     ah, 0x3B
        int     0x21

.finish_ae01:
        ; Signal COMMAND.COM that EXOSH executed the command: set [orig_DS:orig_SI] = 0
        pop     si
        pop     ds
        mov     byte [si], 0

        pop     es
        pop     ds
        pop     di
        pop     si
        pop     dx
        pop     cx
        pop     bx
        pop     ax
        iret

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
