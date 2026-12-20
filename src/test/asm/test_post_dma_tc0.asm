; test_post_dma_tc0.asm -- POST PDMA: DMA Channel 0 Terminal Count test
;
; Faithful reproduction of the GLABIOS POST DMA/DRAM refresh initialization
; and the TC0 status check (GLABIOS lines 3503-3660, 4992-5003).
;
; BIOS sequence:
;   [9]   Disable DMA controller (command register bit 2)
;   [10]  PIT channel 1 test: mode 2 (rate gen), R/W lo/hi
;   [12]  Master reset DMA, test address/count registers
;   [13]  Set DMA channel 0 count to 0xFFFF, mode 0x58
;         (single, auto-init, read, ch0)
;   [13B] PIT channel 1: load DRAM_REFRESH divisor (18)
;   [13C] Enable DMA, clear all masks
;   [13D] Set default mode for channels 1-3
;   ...BIOS runs RAM test, keyboard test, video test, etc...
;   [27B] IN AL, DMA_CMD / TEST AL, TC0 / JNZ OK / SET PDMA
;
; The BIOS does NOT poll TC0. It programs refresh, runs hundreds of
; lines of other POST tests (several seconds worth), then does a
; single read of the status register. We simulate that elapsed time
; with nested delay loops equivalent to the real POST work.
;
; Expected results:
;   [0500] = 0x0001   TC0 bit set (DRAM refresh completed)
;   [0502] = status   Raw DMA status register value

; @name POST PDMA (DMA TC0)
; @expect 0500 0001 TC0 bit set
; @dump   0502 Raw DMA status register

cpu 8086
org 0x0100

%define DMA_CH0_CNT   0x01   ; DMA_0_C
%define DMA_CMD       0x08   ; command (write) / status (read)
%define DMA_MODE      0x0B   ; mode register
%define DMA_RESET     0x0D   ; master clear
%define DMA_MASK_RST  0x0E   ; clear mask register (unmask all)
%define PIT_CTRL      0x43
%define PIT_CH1       0x41

    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x0800

    ; Zero results
    mov word [0x0500], 0x0000
    mov word [0x0502], 0x0000

    ; ================================================================
    ; [9] Disable the 8237 DMA controller chip (GLABIOS line 3503)
    ; ================================================================
    mov al, 0x04            ; DDIS bit (bit 2) = disable controller
    out DMA_CMD, al

    ; ================================================================
    ; [10] PIT channel 1 test / setup (GLABIOS line 3529)
    ; Control Word: SC=1, RW=11 (lo/hi), Mode=2 (rate gen), BCD=0
    ; = 01_11_010_0 = 0x74
    ; ================================================================
    mov al, 0x74            ; PIT_CW <1, 11b, 2>
    out PIT_CTRL, al
    out PIT_CH1, al         ; set low byte (any value for test)
    out PIT_CH1, al         ; set high byte (any value for test)

    ; ================================================================
    ; [12] Master Reset DMA (GLABIOS line 3607)
    ; ================================================================
    out DMA_RESET, al       ; master reset (any value)

    ; ================================================================
    ; [13] Set Counter DMA Channel 0 for memory refresh (line 3619)
    ;      BIOS uses 0xFFFF; we use 0x00FF (256 transfers, ~3.9ms
    ;      at divisor 18) so the test completes in under 50ms.
    ; ================================================================
    mov al, 0xFF
    out DMA_CH0_CNT, al     ; write low order bits
    nop                     ; I/O delay (BIOS has NOP here)
    xor al, al
    out DMA_CH0_CNT, al     ; write high order bits

    ; ================================================================
    ; [13] Set Mode DMA Channel 0 (line 3639)
    ;      DMA_MR <1,0,1,2,0> = 0x58
    ;      Single, addr inc, auto-init, read, channel 0
    ; ================================================================
    mov al, 0x58
    out DMA_MODE, al

    ; ================================================================
    ; [13B] PIT channel 1: load DRAM_REFRESH divisor (line 3645)
    ;       DRAM_REFRESH = 18 (fits in one byte, < 0xFF)
    ; ================================================================
    mov al, 18              ; LOW DRAM_REFRESH
    out PIT_CH1, al

    ; ================================================================
    ; [13C] Enable DMA controller and clear all masks (line 3656)
    ;       DMA_CR <> = 0x00 (all bits clear = enabled)
    ; ================================================================
    mov al, 0x00
    out DMA_CMD, al         ; enable controller
    mov cl, 3               ; delay + loop count for [13D]
    out DMA_MASK_RST, al    ; clear mask on all channels (unmask all)

    ; ================================================================
    ; [13D] Set default Mode for DMA Channels 1-3 (line 3673)
    ;       DMA_MR <1,0,0,0,1> = 0x41 (ch1), 0x42 (ch2), 0x43 (ch3)
    ; ================================================================
    mov al, 0x41            ; start with channel 1
.dma_setup_ch:
    out DMA_MODE, al
    inc ax                  ; next channel
    loop .dma_setup_ch

    ; ================================================================
    ; Between [13D] and [27B], the real BIOS runs:
    ;   - RAM test ([14]-[20])
    ;   - PIC init and test ([21]-[22])
    ;   - Keyboard reset and test ([23]-[26])
    ;   - Video init ([27])
    ; That's millions of clock cycles -- enough for 65536 DMA refresh
    ; transfers at 1 per 72 CLK (~4.7M CLK total).
    ; We burn equivalent time here.
    ; ================================================================
    ; ~50ms delay: 14000 * ~17 cycles = ~238K CLK = ~50ms at 4.77 MHz
    mov cx, 14000
.post_delay:
    nop
    loop .post_delay

    ; ================================================================
    ; [27B] BIOS DMA TC0 check (GLABIOS line 4998)
    ;
    ; Single read, no polling -- just like the real BIOS.
    ; ================================================================
    in al, DMA_CMD          ; verify DMA status register
    xor ah, ah
    mov [0x0502], ax        ; store raw status

    test al, 0x01           ; TC0 bit (channel 0 terminal count)
    jz .pdma_fail
    mov word [0x0500], 0x0001   ; TC0 set -- pass
.pdma_fail:

    int3
