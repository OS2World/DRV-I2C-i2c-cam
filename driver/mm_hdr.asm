; SPDX-License-Identifier: GPL-2.0-only
; mm_hdr.asm - device driver header, segment layout and strategy entry of I2CCAM$ (NASM, OMF).
; Same layout rules as the RTL88EU driver: the header is the first item of the first data segment;
; this module is linked FIRST, mm_end.asm LAST.
        bits 16

segment HEADER  class=HEADER   align=2 public use16
segment CONST   class=CONST    align=2 public use16
segment _DATA   class=DATA     align=2 public use16
segment _BSS    class=BSS      align=2 public use16
segment RTEND   class=ENDDATA  align=2 public use16
segment _TEXT   class=CODE     align=2 public use16

group DGROUP HEADER CONST _DATA _BSS RTEND

ATTR_CHAR       equ 0x8000
ATTR_OPENCLOSE  equ 0x0800
ATTR_LEVEL3     equ 0x0180
CAP_NONE        equ 0x00000000

extern _mm_strategy                             ; C: void __cdecl mm_strategy(RPH far *rp)

segment HEADER
global mm_head
mm_head:
        dd      -1
        dw      ATTR_CHAR | ATTR_OPENCLOSE | ATTR_LEVEL3
        dw      mm_strategy_entry
        dw      0                               ; no IDC entry
        db      'I2CCAM$ '                      ; 8-byte device name (padded with a blank)
        times 8 db 0
        dd      CAP_NONE

segment _DATA
global _mm_devhelp
_mm_devhelp:
        dd      0

segment _TEXT
global mm_strategy_entry
mm_strategy_entry:
        push    es
        push    bx
        call    _mm_strategy
        add     sp, 4
        retf
