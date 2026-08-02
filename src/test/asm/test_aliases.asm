; test_aliases.asm -- Undocumented 8088 opcode aliases
;
; A real 8088's decoder collapses several opcode rows; period software
; (CPU detection, copy protection) relies on it, and 186+ binaries
; misbehave through it in characteristic ways:
;
;   60h-6Fh execute as aliases of 70h-7Fh (short Jcc) -- NOT PUSHA/
;   POPA/PUSH-imm/INS/OUTS. This is why stock CTMOUSE 2.1b4 (whose IRQ
;   handler is framed in PUSHA/POPA) crashes on a real 8088.
;
;   C0h/C1h execute as aliases of C2h/C3h (RET imm16 / RET) -- NOT the
;   186 shift-by-immediate group.
;
;   D6h is SALC: AL = CF ? FFh : 00h.
;
; All alias bytes are hand-encoded with db (NASM in cpu 8086 mode
; rightly refuses the 186 mnemonics).
;
; Results:
;   [0500] = 0x0001   60h (alias JO) taken when OF=1
;   [0502] = 0x0001   61h (alias JNO) taken when OF=0
;   [0504] = 0x0001   C1h executed as RET (not 186 shift)
;   [0506] = 0x0001   C0h executed as RET imm16 (not 186 shift)
;   [0508] = 0x00FF   SALC with CF=1
;   [050A] = 0x0000   SALC with CF=0

; @name 8088 undocumented opcode aliases
; @expect 0500 0001 60h = JO alias (taken, OF=1)
; @expect 0502 0001 61h = JNO alias (taken, OF=0)
; @expect 0504 0001 C1h = RET alias
; @expect 0506 0001 C0h = RET imm16 alias
; @expect 0508 00FF SALC, CF=1
; @expect 050A 0000 SALC, CF=0

cpu 8086
org 0x0100

    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    mov word [0x0500], 0
    mov word [0x0502], 0
    mov word [0x0504], 0
    mov word [0x0506], 0
    mov word [0x0508], 0x55AA   ; poison: must be overwritten
    mov word [0x050A], 0x55AA

    ; ---- 60h = JO alias: force OF=1, expect the jump taken ----
    mov al, 0x7F
    inc al                      ; 7F -> 80 sets OF
    db 0x60, 0x02               ; alias of JO +2
    jmp .jo_done                ; not taken = alias broken (2 bytes)
    mov word [0x0500], 1        ; landed = taken
.jo_done:

    ; ---- 61h = JNO alias: clear OF, expect the jump taken ----
    xor ax, ax                  ; clears OF
    db 0x61, 0x02               ; alias of JNO +2
    jmp .jno_done               ; not taken = alias broken
    mov word [0x0502], 1
.jno_done:

    ; ---- C1h = RET alias ----
    ; The routine body is chosen so BOTH behaviors return cleanly:
    ; on a real 8088, C1 is RET and the marker write never runs; on a
    ; 186-style decode, "C1 C0 01" is ROL AX,1 and execution falls
    ; through to the marker write and an explicit RET.
    mov byte [0x05F8], 1        ; assume honest 8088
    call .c1_probe
    cmp byte [0x05F8], 1
    jne .c1_done
    mov word [0x0504], 1
.c1_done:

    ; ---- C0h = RET imm16 alias ----
    ; Push a dummy word; C0 02 00 must return AND discard it (RET 2).
    ; On a 186-style decode "C0 02 00" would be ROL BYTE [BP+SI],0 --
    ; which neither returns nor unwinds; the fall-through path flags it.
    mov byte [0x05F9], 1
    push ax                     ; dummy word for RET 2 to discard
    mov bx, sp                  ; remember SP with dummy pushed
    call .c0_probe
    ; if RET 2 worked: dummy gone, SP is back to BX+2
    add bx, 2
    cmp bx, sp
    jne .c0_done
    cmp byte [0x05F9], 1
    jne .c0_done
    mov word [0x0506], 1
    jmp .c0_end
.c0_done:
    mov sp, 0x0800              ; repair stack whatever happened
.c0_end:

    ; ---- D6h = SALC ----
    mov ah, 0
    mov al, 0x55
    stc
    db 0xD6                     ; SALC: AL = FF (CF=1)
    mov [0x0508], ax
    mov al, 0x55
    clc
    db 0xD6                     ; SALC: AL = 00 (CF=0)
    mov [0x050A], ax

    cli
    int3

; ---------------------------------------------------------------------
.c1_probe:
    db 0xC1, 0xC0, 0x01         ; 8088: RET (C0 01 never fetched)
                                ; 186: ROL AX,1 then falls through
    mov byte [0x05F8], 0        ; reached only on 186-style decode
    ret

.c0_probe:
    db 0xC0, 0x02, 0x00         ; 8088: RET 0002
                                ; 186: ROL BYTE [BP+SI],02 falls through
    mov byte [0x05F9], 0        ; reached only on 186-style decode
    ret
