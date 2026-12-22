; Z:\LOADFIX.COM — Authentic real-mode DOSBox LOADFIX for MiSTer eXoDOS / QEMU
; Supports all 3 DOSBox invocation modes:
;   1. LOADFIX -f                      : free resident LOADFIX memory blocks
;   2. LOADFIX [-<kb>]                 : allocate padding so free RAM >= 64KB (TSR)
;   3. LOADFIX [-<kb>] prog [args...]  : allocate padding, EXEC prog, exit with child code
bits 16
org 0x100

start:
    ; Parse command tail at [80h]
    xor cx, cx
    mov cl, [0x80]
    mov si, 0x81
    mov word [pad_kb], 64
    mov byte [mode_free], 0

.skip1:
    test cx, cx
    jz .no_prog
    mov al, [si]
    cmp al, ' '
    je .s1n
    cmp al, 9
    je .s1n
    cmp al, 0x0D
    je .no_prog
    jmp .chk_opt
.s1n:
    inc si
    dec cx
    jmp .skip1

.chk_opt:
    cmp byte [si], '-'
    je .is_opt
    cmp byte [si], '/'
    jne .got_prog
.is_opt:
    inc si
    dec cx
    test cx, cx
    jz .no_prog
    mov al, [si]
    and al, 0xDF
    cmp al, 'F'
    je .do_free
    ; Parse -<kb> decimal
    xor ax, ax
.dloop:
    test cx, cx
    jz .got_kb
    mov bl, [si]
    cmp bl, '0'
    jb .got_kb
    cmp bl, '9'
    ja .got_kb
    sub bl, '0'
    xor bh, bh
    mov dx, 10
    mul dx
    add ax, bx
    inc si
    dec cx
    jmp .dloop
.got_kb:
    test ax, ax
    jz .skip1
    cmp ax, 512
    jbe .store_kb
    mov ax, 512
.store_kb:
    mov [pad_kb], ax
    jmp .skip1

; --- Mode 1: LOADFIX -f (walk MCB chain and free our 'EXOLFIX' blocks) ---
.do_free:
    mov ah, 0x52        ; Get List of Lists -> ES:BX
    int 0x21
    mov ax, [es:bx - 2] ; First MCB segment
.mcb_loop:
    mov es, ax
    mov dl, [es:0]      ; 'M' or 'Z'
    ; Check if MCB name at offset 8 == "EXOLFIX"
    cmp word [es:8], 'XE'
    jne .mcb_next
    cmp word [es:10], 'LO'
    jne .mcb_next
    cmp word [es:12], 'IF'
    jne .mcb_next
    ; Free this block (segment = ax + 1)
    push ax
    push dx
    inc ax
    mov es, ax
    mov ah, 0x49
    int 0x21
    pop dx
    pop ax
    mov es, ax
.mcb_next:
    cmp dl, 'Z'
    je .free_done
    cmp dl, 'M'
    jne .free_done
    mov bx, [es:3]      ; Block size in paragraphs
    add ax, bx
    inc ax
    jmp .mcb_loop
.free_done:
    mov ax, 0x4C00
    int 0x21

; --- Mode 2: Bare LOADFIX [-kb] (stay resident so next program loads >= 64KB) ---
.no_prog:
    ; Compute paragraphs needed: max(pad_kb * 64, 0x1000 - CS) if CS < 0x1000
    mov ax, [pad_kb]
    mov cl, 6
    shl ax, cl          ; AX = pad_kb * 64 paragraphs
    mov bx, cs
    cmp bx, 0x1000
    jae .keep_ax
    mov dx, 0x1000
    sub dx, bx
    cmp ax, dx
    jae .keep_ax
    mov ax, dx
.keep_ax:
    ; Minimum resident paragraphs = (prog_end + 15) >> 4
    mov dx, prog_end + 15
    shr dx, 4
    cmp ax, dx
    jae .tag_tsr
    mov ax, dx
.tag_tsr:
    ; Tag our MCB name (CS-1:0008) with "EXOLFIX\0" so -f can free us later
    push ax
    mov bx, cs
    dec bx
    mov es, bx
    mov word [es:8], 'XE'
    mov word [es:10], 'LO'
    mov word [es:12], 'IF'
    mov word [es:14], 'X'
    ; Free environment block to avoid leaking env MCB
    mov ax, [0x2C]
    test ax, ax
    jz .no_env
    mov es, ax
    mov ah, 0x49
    int 0x21
.no_env:
    pop dx              ; DX = resident paragraphs
    mov ax, 0x3100      ; DOS Terminate and Stay Resident
    int 0x21

; --- Mode 3: LOADFIX [-kb] prog.exe [args] ---
.got_prog:
    ; Copy program filename into prog_name (NUL-terminated)
    mov di, prog_name
.cp_name:
    test cx, cx
    jz .name_end
    mov al, [si]
    cmp al, ' '
    je .name_end
    cmp al, 9
    je .name_end
    cmp al, 0x0D
    je .name_end
    stosb
    inc si
    dec cx
    cmp di, prog_name + 124
    jb .cp_name
.name_end:
    mov byte [di], 0

    ; Append ".EXE" if no dot in filename? Wait: try exact first, then .EXE, then .COM
    ; Build child command tail at child_tail (len byte + chars + CR)
    mov di, child_tail + 1
    xor bx, bx
.cp_tail:
    test cx, cx
    jz .tail_end
    mov al, [si]
    cmp al, 0x0D
    je .tail_end
    stosb
    inc bx
    inc si
    dec cx
    cmp bx, 125
    jb .cp_tail
.tail_end:
    mov byte [di], 0x0D
    mov [child_tail], bl

    ; Shrink our MCB to pad_paras (padding sits inside CS segment before EXEC!)
    mov bx, [pad_kb]
    mov cl, 6
    shl bx, cl          ; pad_kb * 64 paragraphs
    mov ax, cs
    cmp ax, 0x1000
    jae .chk_min
    mov dx, 0x1000
    sub dx, ax
    cmp bx, dx
    jae .chk_min
    mov bx, dx
.chk_min:
    mov dx, prog_end + 256 + 15
    shr dx, 4
    cmp bx, dx
    jae .do_shrink
    mov bx, dx
.do_shrink:
    ; Move SP safely inside shrunk block before INT 21h AH=4Ah
    mov sp, prog_end + 250
    push cs
    pop es
    mov ah, 0x4A
    int 0x21

    ; Prepare EXEC parameter block
    mov word [exec_blk + 0], 0          ; inherit environment
    mov word [exec_blk + 2], child_tail
    mov word [exec_blk + 4], cs
    mov word [exec_blk + 6], 0x5C       ; FCB1
    mov word [exec_blk + 8], cs
    mov word [exec_blk + 10], 0x6C      ; FCB2
    mov word [exec_blk + 12], cs

    ; Try executing prog_name; if file not found & no '.', try .EXE then .COM
    call try_exec
    jnc .exec_ok

    ; Check if prog_name already contains '.'
    mov si, prog_name
.chk_dot:
    lodsb
    test al, al
    jz .append_exe
    cmp al, '.'
    je .exec_fail
    jmp .chk_dot

.append_exe:
    dec si              ; points to NUL
    mov [dot_pos], si
    mov dword [si], '.EXE'
    mov byte [si + 4], 0
    call try_exec
    jnc .exec_ok

    mov si, [dot_pos]
    mov dword [si], '.COM'
    mov byte [si + 4], 0
    call try_exec
    jnc .exec_ok

.exec_fail:
    mov ax, 0x4C01
    int 0x21

.exec_ok:
    mov ah, 0x4D        ; Get child return code -> AL
    int 0x21
    mov ah, 0x4C
    int 0x21

try_exec:
    mov [save_sp], sp
    mov [save_ss], ss
    mov ax, 0x4B00
    mov dx, prog_name
    mov bx, exec_blk
    push cs
    pop ds
    push cs
    pop es
    int 0x21
    cli
    mov ss, [cs:save_ss]
    mov sp, [cs:save_sp]
    sti
    push cs
    pop ds
    push cs
    pop es
    ret

pad_kb:     dw 64
mode_free:  db 0
dot_pos:    dw 0
save_sp:    dw 0
save_ss:    dw 0
exec_blk:   times 14 db 0
prog_name:  times 136 db 0
child_tail: times 130 db 0
prog_end:
