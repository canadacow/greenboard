; test_rom_read_refresh.asm -- Fetch an opcode from ROM as the first bus
; cycle after a refresh.
;
; While the 8237A holds the bus, U14 (the command-strobe transceiver)
; points from the X side to the CPU side. When the bus comes back it has
; to turn round before the 8288's first command, or ~XMEMR follows ~MEMR
; one clock late. A RAM read tolerates that; a ROM read does not: the
; ROM is selected a clock late, its byte reaches the XD bus after the
; CPU has sampled, and the CPU gets whatever was left on the D bus.
;
; It happens when a ROM fetch is waiting for the bus during a refresh,
; so that its T1 comes one clock after HLDA drops. The instruction after
; a REP MOVSW in ROM does that whenever the refresh lands on the end of
; the move: the BIOS scroll routine, so repeated "dir/w" crashed DOS (its
; "add di,bx" was fetched as the last byte moved, "pop es").
;
; The test calls the row-move routine in the 27-Oct-82 BIOS (F000:F328):
;
;     mov cl,dl / push si / push di / rep movsw / pop di / pop si / ret
;
; with a buffer of 5E bytes. 5E is "pop si": if the fetch of "pop di"
; (5F) returns the last byte moved instead, the routine still returns,
; but with DI left at the end of the destination. The routine ends in a
; near RET, so the return goes through a RETF byte that is also in ROM
; (F000:E02D). The word count and a short delay vary from call to call
; to walk the end of the move across the refresh period.
;
; The harness runs every test twice, the second time with refresh on.
;
; Loaded at 0100:0100 (physical 0x01100).
;
; Expected results:
;   [0500] = 0x0000   calls that came back with SI or DI wrong
;   [0502] = 0x0FA0   calls completed (4000)

; @name ROM opcode fetch after refresh
; @expect 0500 0000 SI and DI came back intact every time
; @expect 0502 0FA0 All 4000 calls returned
;
cpu 8086
org 0x0100

ROW_MOVE equ 0xF328
ROM_RETF equ 0xE02D         ; a CB byte
SRC      equ 0x2000
DST      equ 0x3000

    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800
    cld
    mov word [0x0500], 0x0000
    mov word [0x0502], 0x0000

    mov di, SRC             ; source buffer: all 5E
    mov cx, 64
    mov ax, 0x5E5E
    rep stosw

    xor bx, bx              ; call number

.next:
    ; 1..8 trips round an empty loop: shifts this call against refresh
    mov cx, bx
    and cx, 7
    inc cx
.delay:
    loop .delay

    mov dx, bx              ; DL = words to move, 1..32
    and dx, 0x1F
    inc dx
    xor cx, cx              ; the routine loads only CL
    mov si, SRC
    mov di, DST

    push cs
    mov ax, .back
    push ax                 ; far return address for the RETF in ROM
    mov ax, ROM_RETF
    push ax                 ; near return address for the routine's RET
    jmp 0xF000:ROW_MOVE
.back:
    cmp si, SRC
    jne .bad
    cmp di, DST
    je .ok
.bad:
    inc word [0x0500]
.ok:
    inc bx
    cmp bx, 4000
    jne .next

    mov [0x0502], bx
    int3
