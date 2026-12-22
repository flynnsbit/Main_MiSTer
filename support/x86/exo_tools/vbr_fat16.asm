; vbr_fat16.asm — 512-byte MS-DOS 7.1 (MSWIN4.1) FAT16 Volume Boot Record
; Boots genuine Win98/MS-DOS 7.1 IO.SYS from a FAT16 partition (CHS or LBA INT 13h AH=42h).
; Exact IO.SYS 0070:0200 handoff contract:
;   DS = ES = SS = 0000, BP = 7C00h
;   [BP-4] (dword) = Data Area start LBA (hidden + reserved + num_fats*fat_sz + root_secs)
;   Stack at SP = saved INT 1Eh (2 dwords: original vector + ptr 0000:0078)
;   SI:DI = 32-bit first cluster of IO.SYS (SI=0, DI=cluster)
;   0070:0000..0070:07FF = first 4 sectors (2048 bytes) of IO.SYS ("MZ" + "BJ")
;   [BP+0x1EE] = pointer to NUL-terminated error message table
;   [BP+0x02]  = 0x0E if INT 13h LBA extensions supported, else 0x90
bits 16
org 0x7C00

    jmp short boot_start
    nop                         ; [BP+02h]: overwritten with 0x0E if LBA active

; Standard DOS 3.31 + FAT16 Extended BPB (patched by Fat16VhdWriter at format time)
oem_name:       db "MSWIN4.1"   ; +03
bytes_per_sec:  dw 512          ; +0B
sec_per_clus:   db 8            ; +0D
rsvd_sec_cnt:   dw 1            ; +0E
num_fats:       db 2            ; +10
root_ent_cnt:   dw 512          ; +11
tot_sec_16:     dw 0            ; +13
media_type:     db 0xF8         ; +15
fat_sz_16:      dw 0            ; +16 (non-zero tells IO.SYS this is FAT16!)
sec_per_trk:    dw 63           ; +18
num_heads:      dw 16           ; +1A
hidd_sec:       dd 63           ; +1C
tot_sec_32:     dd 0            ; +20
drv_num:        db 0x80         ; +24
reserved1:      db 0            ; +25
boot_sig:       db 0x29         ; +26
vol_id:         dd 0x12345678   ; +27
vol_lab:        db "EXODOS     "; +2B
fs_type:        db "FAT16   "   ; +36

boot_start:
    cli
    xor cx, cx
    mov ss, cx
    mov sp, 0x7BF8              ; [7BFC] = BP-4 (data_start_lba), [7BF8] = BP-8
    mov es, cx
    mov bp, 0x0078              ; INT 1Eh vector (diskette param table)
    lds si, [bp]
    push ds                     ; push orig INT 1Eh seg
    push si                     ; push orig INT 1Eh off
    push ss                     ; push 0000
    push bp                     ; push 0078
    mov di, 0x0522
    mov [bp], di
    mov [bp+2], cx
    mov cl, 11
    cld
    rep movsb
    mov ds, cx
    mov bp, 0x7C00
    mov byte [di-2], 0x0F
    mov ax, [bp+0x18]
    mov [di-7], al
    mov [bp+0x24], dl           ; store BIOS boot drive (0x80)
    sti

    ; Probe BIOS INT 13h LBA extensions (AH=41h, BX=55AAh)
    mov ah, 0x41
    mov bx, 0x55AA
    int 0x13
    jc .no_lba
    cmp bx, 0xAA55
    jne .no_lba
    test cl, 1
    jz .no_lba
    mov byte [bp+2], 0x0E       ; tell both VBR & IO.SYS to use LBA AH=42h
.no_lba:

    ; Compute root_dir_lba = hidd_sec + rsvd_sec_cnt + num_fats * fat_sz_16
    movzx eax, byte [bp+0x10]
    movzx ecx, word [bp+0x16]
    mul ecx
    movzx ecx, word [bp+0x0E]
    add eax, ecx
    add eax, [bp+0x1C]
    push eax                    ; save root_dir_lba

    ; Compute root_dir_sectors = (root_ent_cnt * 32 + 511) / 512 = root_ent_cnt >> 4
    movzx ebx, word [bp+0x11]
    shr ebx, 4

    ; data_start_lba = root_dir_lba + root_dir_sectors -> store at [BP-4]!
    lea edx, [eax+ebx]
    mov [bp-4], edx

    ; Scan root directory sectors at 0000:0700 for "IO      SYS"
    pop eax
    mov dx, bx
.scan_sec:
    push eax
    push dx
    mov bx, 0x0700
    mov cx, 1
    call read_sectors
    pop dx
    pop eax
    jc err_halt

    mov di, 0x0700
    mov cx, 16
.scan_ent:
    cmp byte [di], 0
    je err_halt
    push di
    push cx
    mov si, io_sys_name
    mov cx, 11
    repe cmpsb
    pop cx
    pop di
    je .found_io
    add di, 32
    loop .scan_ent

    inc eax
    dec dx
    jnz .scan_sec
    jmp err_halt

.found_io:
    movzx eax, word [di + 0x1A]
    cmp ax, 2
    jb err_halt
    push ax                     ; save first cluster (for DI at handoff)

    sub eax, 2
    movzx ecx, byte [bp+0x0D]
    mul ecx
    add eax, [bp-4]

    ; Load first 4 sectors (2048 bytes) of IO.SYS to 0070:0000 (0000:0700)
    mov bx, 0x0700
    mov cx, 4
    call read_sectors
    jc err_halt

    cmp word [0x0700], 0x5A4D
    jne err_halt
    cmp word [0x0900], 0x4A42
    jne err_halt

    pop di                      ; DI = IO.SYS first cluster
    xor si, si                  ; SI = 0 (high word of cluster)
    mov dl, [bp+0x24]
    jmp 0x0070:0x0200

read_sectors:
.loop:
    push eax
    push bx
    push cx
    push dx

    cmp byte [bp+2], 0x0E
    jne .chs

    push dword 0
    push eax
    push es
    push bx
    push word 1
    push word 0x0010
    mov si, sp
    mov ah, 0x42
    mov dl, [bp+0x24]
    int 0x13
    lea sp, [si+16]
    jmp .done_one

.chs:
    xor edx, edx
    movzx ecx, word [bp+0x18]
    div ecx
    inc dx
    mov cl, dl
    xor edx, edx
    movzx ecx, word [bp+0x1A]
    div ecx
    mov dh, dl
    mov ch, al
    shl ah, 6
    or cl, ah
    mov ax, 0x0201
    mov dl, [bp+0x24]
    int 0x13

.done_one:
    pop dx
    pop cx
    pop bx
    pop eax
    jc .fail
    inc eax
    add bx, 512
    loop .loop
    clc
.fail:
    ret

err_halt:
    mov si, msg_sys
.pr:
    lodsb
    test al, al
    jz .wk
    mov ah, 0x0E
    int 0x10
    jmp .pr
.wk:
    xor ax, ax
    int 0x16
    int 0x19

msg_tbl:
    db 0x03, 0x18, 0x01, 0x27
msg_sys:
    db 13, 10, "Disk error", 0
io_sys_name:
    db "IO      SYS"

times (0x1EE - ($ - $$)) db 0
    dw msg_tbl
    db 0
    db "WINBOOT SYS", 0, 0
    dw 0xAA55
