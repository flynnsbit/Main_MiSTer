; =============================================================================
; Z:\R200FIX.COM - Zero-Patch eXoDOS DOS Compatibility TSR (UMB-Resident)
;
; Solves THREE classic DOS-on-fast-486/HMA compatibility bugs at the DOS/BIOS
; layer without EVER modifying a single game file or .ZIP archive:
;
; 1. Borland Turbo/Borland Pascal 5.x/6.x/7.x CRT Runtime Error 200 (INT 00h):
;    Hooks INT 21h AX=2500h/3500h so our INT 00h handler stays above TP's
;    SYSTEM unit. Clamps 16-bit quotient overflow to AX=0xFFFF, DX=0 on:
;      - `DIV CX` (F7 F1) or `DIV BX` (F7 F3) with divisor == 55 (0x37)
;      - `DIV CX` or `DIV BX` preceded by `not ax; not dx` (F7 D0 F7 D2 at
;        CS:IP-7, covering TPPATCH/custom CRT divisors like 110, 160, etc.)
;    All real divide-by-zero faults chain cleanly to the program's handler.
;
; 2. Automatic EXEPACK <64KB Loader (INT 21h AX=4B00h EXEC hook):
;    With DOS=HIGH (A20 enabled), EXEPACK & XOR-wrapped EXEPACK binaries
;    loaded below segment 0x1000 wrap ES:DI into HMA and abort with
;    "Packed file is corrupt". On EXEC (4B00h), we peek the 28-byte MZ header:
;    if MZ + <=300KB + e_crlc==0 (no relocs) + e_cs>=0x40 (stub at end) and
;    lowest free MCB < 0x1000, we temporarily reserve padding up to 0x1000,
;    run the child above 64KB, and free the padding immediately on return.
;    Zero conventional RAM overhead for non-EXEPACK games!
;
; 3. Creative Labs SBFMDRV Free-Interrupt Hygiene (on install):
;    SeaBIOS fills IVT 0x80..0xBF with dummy F000:FF53 IRET stubs, causing
;    SBFMDRV.COM to abort with "Error 0003: No interrupt vector available".
;    On install, any IVT slot in 0x80..0xBF pointing to a single IRET (0xCF)
;    in ROM (>= 0xF000) is zeroed cleanly to 0000:0000.
;
; Resident footprint: ~500 bytes (loads into UMB via `LH Z:\R200FIX.COM`).
; =============================================================================
        BITS 16
        ORG 0x100

start:
        jmp     install

sig:            db "R200F2"
old_21_off:     dw 0
old_21_seg:     dw 0
chain_00_off:   dw 0
chain_00_seg:   dw 0
in_probe:       db 0
pad_depth:      db 0
pad_stack:      times 4 dw 0
saved_strat:    dw 0
saved_link:     db 0
mz_hdr:         times 36 db 0

; -----------------------------------------------------------------------------
; INT 00h handler (Divide Error)
; Stack on entry: [SP+0]=IP, [SP+2]=CS, [SP+4]=FLAGS
; -----------------------------------------------------------------------------
int00_handler:
        push    bp
        mov     bp, sp
        push    ax
        push    es
        push    di

        mov     di, [bp+2]              ; saved IP
        mov     es, [bp+4]              ; saved CS
        mov     ax, [es:di]             ; faulting opcode word

        cmp     ax, 0xF1F7              ; `DIV CX` (F7 F1)
        jne     .chk_bx
        mov     ax, cx
        jmp     .chk_crt

.chk_bx:
        cmp     ax, 0xF3F7              ; `DIV BX` (F7 F3)
        jne     .chain00
        mov     ax, bx

.chk_crt:
        test    ax, ax                  ; never mask genuine divide-by-zero
        jz      .chain00
        cmp     dx, ax                  ; must actually overflow 16-bit quotient
        jb      .chain00
        cmp     ax, 55                  ; standard Borland CRT divisor (55ms)
        je      .fix_div
        cmp     ax, 100                 ; Apogee/TP 100Hz delay calibration (e.g. Arctic Adventure)
        je      .fix_div
        ; Also match patched/custom Borland CRT (`not ax; not dx; mov r,imm; div r`)
        cmp     di, 7
        jb      .chain00
        cmp     word [es:di-7], 0xD0F7  ; `not ax`
        jne     .chain00
        cmp     word [es:di-5], 0xD2F7  ; `not dx`
        jne     .chain00

.fix_div:
        add     word [bp+2], 2          ; skip 2-byte DIV instruction
        pop     di
        pop     es
        add     sp, 2                   ; discard saved AX
        pop     bp
        mov     ax, 0xFFFF
        xor     dx, dx
        iret

.chain00:
        pop     di
        pop     es
        pop     ax
        pop     bp
        jmp     far [cs:chain_00_off]

; -----------------------------------------------------------------------------
; INT 21h handler:
;   - Virtualize AX=2500h / AX=3500h so INT 00h stays on top
;   - Auto-pad EXEPACK binaries above 64KB on AX=4B00h (EXEC)
; -----------------------------------------------------------------------------
int21_handler:
        cmp     ax, 0x2500
        je      .set_00
        cmp     ax, 0x3500
        je      .get_00
        cmp     ax, 0x4B00
        je      .chk_exec
        cmp     ax, 0x4B01
        je      .chk_exec
        jmp     far [cs:old_21_off]

.set_00:
        mov     [cs:chain_00_off], dx
        mov     [cs:chain_00_seg], ds
        iret

.get_00:
        mov     bx, [cs:chain_00_off]
        mov     es, [cs:chain_00_seg]
        iret

.chk_exec:
        cmp     byte [cs:in_probe], 0
        jne     .chain21
        cmp     byte [cs:pad_depth], 4
        jae     .chain21

        mov     byte [cs:in_probe], 1
        push    ax
        push    bx
        push    cx
        push    dx
        push    si
        push    di
        push    bp
        push    ds
        push    es

        ; Open target file DS:DX read-only
        mov     ax, 0x3D00
        pushf
        call    far [cs:old_21_off]
        jc      .no_pad

        mov     bx, ax                  ; file handle
        push    cs
        pop     ds
        mov     dx, mz_hdr
        mov     cx, 36
        mov     ah, 0x3F
        pushf
        call    far [cs:old_21_off]
        pushf
        push    ax
        mov     ah, 0x3E                ; close handle
        pushf
        call    far [cs:old_21_off]
        pop     ax
        popf
        jc      .no_pad
        cmp     ax, 28
        jb      .no_pad

        ; Exclude non-EXEPACK packers that also have e_crlc==0 & stub at end
        ; (LZEXE 0.90/0.91 "LZ09"/"LZ91" at +0x1C; PKLITE "PK" at +0x1C/+0x1E/+0x20).
        ; Padding those unnecessarily steals ~45 KB of conventional RAM (breaks Sierra SCI1 SQ4!).
        cmp     ax, 30
        jb      .chk_mz_fields
        cmp     word [cs:mz_hdr + 28], 0x5A4C   ; "LZ" (LZ09/LZ91)
        je      .no_pad
        cmp     word [cs:mz_hdr + 28], 0x4B50   ; "PK"
        je      .no_pad
        cmp     ax, 32
        jb      .chk_mz_fields
        cmp     word [cs:mz_hdr + 30], 0x4B50   ; "PK" (PKLITE at +0x1E)
        je      .no_pad
        cmp     ax, 34
        jb      .chk_mz_fields
        cmp     word [cs:mz_hdr + 32], 0x4B50   ; "PK" (PKLITE 1.15+ at +0x20)
        je      .no_pad

.chk_mz_fields:

        ; Inspect MZ header for EXEPACK / encrypted EXEPACK / Pocket Soft .RTLink stub:
        ;   [+0]  == 'MZ' (0x5A4D)
        ;   [+4]  e_cp <= 300 pages (~150 KB; genuine EXEPACK/.RTLink stubs are small)
        ;   [+6]  e_crlc == 0 (packed relocation table inside stub)
        ;   EXEPACK: [+20] e_ip <= 0x0020 && 0x0040 <= [+22] e_cs <= 0x4000
        ;   .RTLink: [+20] e_ip == 0x0071 && 0x0010 <= [+22] e_cs <= 0x4000
        ;            (e.g. Legend Entertainment s201.exe / Spellcasting 201)
        cmp     word [cs:mz_hdr + 0], 0x5A4D
        jne     .no_pad
        cmp     word [cs:mz_hdr + 4], 300
        ja      .no_pad
        cmp     word [cs:mz_hdr + 6], 0
        jne     .no_pad
        cmp     word [cs:mz_hdr + 20], 0x0071
        je      .chk_rtlink_cs
        cmp     word [cs:mz_hdr + 20], 0x0020
        ja      .no_pad
        cmp     word [cs:mz_hdr + 22], 0x0040
        jb      .no_pad
        cmp     word [cs:mz_hdr + 22], 0x4000
        ja      .no_pad
        jmp     .do_pad
.chk_rtlink_cs:
        cmp     word [cs:mz_hdr + 22], 0x0010
        jb      .no_pad
        cmp     word [cs:mz_hdr + 22], 0x4000
        ja      .no_pad
.do_pad:

        ; Force conventional-RAM first-fit while probing lowest free MCB so UMBs
        ; don't fool us into thinking conventional memory is already >= 0x1000!
        mov     ax, 0x5800              ; get allocation strategy -> AX
        pushf
        call    far [cs:old_21_off]
        mov     [cs:saved_strat], ax
        mov     ax, 0x5802              ; get UMB link state -> AL
        pushf
        call    far [cs:old_21_off]
        mov     [cs:saved_link], al

        mov     ax, 0x5803              ; unlink UMBs temporarily
        xor     bx, bx
        pushf
        call    far [cs:old_21_off]
        mov     ax, 0x5801              ; low-mem first fit
        xor     bx, bx
        pushf
        call    far [cs:old_21_off]

        ; Probe lowest free conventional MCB segment
        mov     ah, 0x48
        mov     bx, 1
        pushf
        call    far [cs:old_21_off]
        jc      .restore_strat_no_pad

        cmp     ax, 0x1000              ; already above 64 KB?
        jae     .free_and_restore_no_pad

        ; Resize dummy block so next allocation starts at >= 0x1001 (above 64 KB)
        mov     bx, 0x1000
        sub     bx, ax
        mov     es, ax
        push    ax
        mov     ah, 0x4A
        pushf
        call    far [cs:old_21_off]
        pop     ax
        jc      .free_and_restore_no_pad

        ; Restore caller's UMB link & allocation strategy before EXEC!
        push    ax
        mov     ax, 0x5803
        xor     bx, bx
        mov     bl, [cs:saved_link]
        pushf
        call    far [cs:old_21_off]
        mov     ax, 0x5801
        mov     bx, [cs:saved_strat]
        pushf
        call    far [cs:old_21_off]
        pop     ax

        ; Record pad segment on our 4-deep stack
        xor     bx, bx
        mov     bl, [cs:pad_depth]
        inc     byte [cs:pad_depth]
        shl     bx, 1
        mov     [cs:pad_stack + bx], ax

        mov     byte [cs:in_probe], 0
        pop     es
        pop     ds
        pop     bp
        pop     di
        pop     si
        pop     dx
        pop     cx
        pop     bx
        pop     ax

        ; Execute (4B00h) or Load-Overlay/Patch (4B01h) child above 64 KB!
        pushf
        call    far [cs:old_21_off]

        ; Preserve EXEC return AX and FLAGS (especially CF!), free pad block, return
        pushf
        push    ax
        push    bx
        push    es
        dec     byte [cs:pad_depth]
        xor     bx, bx
        mov     bl, [cs:pad_depth]
        shl     bx, 1
        mov     es, [cs:pad_stack + bx]
        mov     ah, 0x49
        pushf
        call    far [cs:old_21_off]
        pop     es
        pop     bx
        pop     ax
        popf
        retf    2

.free_and_restore_no_pad:
        mov     es, ax
        mov     ah, 0x49
        pushf
        call    far [cs:old_21_off]

.restore_strat_no_pad:
        mov     ax, 0x5803
        xor     bx, bx
        mov     bl, [cs:saved_link]
        pushf
        call    far [cs:old_21_off]
        mov     ax, 0x5801
        mov     bx, [cs:saved_strat]
        pushf
        call    far [cs:old_21_off]

.no_pad:
        mov     byte [cs:in_probe], 0
        pop     es
        pop     ds
        pop     bp
        pop     di
        pop     si
        pop     dx
        pop     cx
        pop     bx
        pop     ax
.chain21:
        jmp     far [cs:old_21_off]

resident_end:

; -----------------------------------------------------------------------------
; Transient installer
; -----------------------------------------------------------------------------
install:
        ; Always clean unused BIOS dummy IRET stubs in IVT 0x80..0xBF (SBFMDRV fix)
        xor     ax, ax
        mov     es, ax
        mov     di, 0x80 * 4
        mov     cx, 64
.clr_ivt:
        mov     ax, [es:di + 2]
        cmp     ax, 0xF000
        jb      .next_ivt
        mov     bx, [es:di]
        push    es
        mov     es, ax
        cmp     byte [es:bx], 0xCF      ; single IRET instruction?
        pop     es
        jne     .next_ivt
        xor     ax, ax
        mov     [es:di], ax
        mov     [es:di + 2], ax
.next_ivt:
        add     di, 4
        loop    .clr_ivt

        ; Avoid double installation (check INT 21h handler segment for sig)
        mov     ax, 0x3521
        int     0x21
        mov     si, sig
        mov     di, sig
        mov     cx, 6
        cld
        repe    cmpsb
        je      .already

        mov     [old_21_off], bx
        mov     [old_21_seg], es

        mov     ax, 0x3500
        int     0x21
        mov     [chain_00_off], bx
        mov     [chain_00_seg], es

        mov     dx, int00_handler
        mov     ax, 0x2500
        int     0x21

        mov     dx, int21_handler
        mov     ax, 0x2521
        int     0x21

        ; Free environment block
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
