; test_memw_no_io.asm -- Verify memory writes don't trigger ISA IO writes
;
; Writes pattern 0xAA to memory addresses 0x3F0-0x3F7 (which happen to
; overlap with FDC IO port range). If the ISA adapter incorrectly treats
; memory writes as IO writes, the FDC would see spurious commands.
;
; The test writes 0xAA to mem 0x3F0-0x3F7, then reads them back.
; If the memory contains 0xAA, the write went to DRAM (correct).
; If the FDC intercepted it, DRAM would still have the old value.
;
; Also writes to IO port 0x31E (testcard) with a known value to verify
; IO writes still work.
;
; Loaded at 0100:0100 (physical 0x01100). DS=0 after reset.
;
; Expected results:
;   [0500] = 0x0001   STOSB to 0x3F0-0x3F7 stayed in DRAM
;   [0502] = 0x0001   IO write to port 0x31E works

; @name MEMW/IO isolation
; @expect 0500 0001 MEMW not leaked to IO
; @expect 0502 0001 IO write works
;
cpu 8086
org 0x0100

    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800
    mov word [0x0500], 0x0000
    mov word [0x0502], 0x0000

; =====================================================================
; Test 1: Reproduce BIOS TEST.03 -> TEST.04 sequence.
; Initialize DMA for memory refresh (like TEST.03 does), then
; fill base RAM via STOSB (like TEST.04 does). The STOSB hits
; physical 0x3F0-0x3F7 which overlaps FDC IO port addresses.
; The ISA adapter must not leak memory writes to IO.
; =====================================================================
    ; Initialize DMA refresh (mirrors BIOS TEST.03 C15 block)
    mov al, 0x54            ; sel timer 1, LSB, mode 2
    out 0x43, al
    mov al, 18              ; refresh divisor
    out 0x41, al
    out 0x0D, al            ; master clear DMA

    mov al, 0xFF            ; ch0 count = 64K
    out 0x01, al
    out 0x01, al
    mov al, 0x58            ; ch0 mode: read, autoinit
    out 0x0B, al
    mov al, 0x00            ; enable DMA controller
    out 0x08, al
    out 0x0A, al            ; unmask ch0

    ; Now fill memory including 0x3F0-0x3F7 via STOSB (TEST.04)
    mov di, 0x03F0
    mov cx, 8
    mov al, 0xAA
    cld
    rep stosb

    ; Read back and verify all 8 bytes are in DRAM
    mov si, 0x03F0
    mov cx, 8
.check:
    lodsb
    cmp al, 0xAA
    jne .test2
    loop .check
    mov word [0x0500], 0x0001

; =====================================================================
; Test 2: IO write to testcard port 0x31E, read back
; =====================================================================
.test2:
    mov al, 0x42
    mov dx, 0x31E           ; test card scratch latch
    out dx, al
    in al, dx
    cmp al, 0x42
    jne .done
    mov word [0x0502], 0x0001

.done:
    int3
