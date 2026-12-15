; SPDX-License-Identifier: GPL-2.0-only
; mm_end.asm - resident-end markers of I2CCAM$ (NASM, OMF).  Link LAST.
        bits 16

segment HEADER  class=HEADER   align=2 public use16
segment CONST   class=CONST    align=2 public use16
segment _DATA   class=DATA     align=2 public use16
segment _BSS    class=BSS      align=2 public use16
segment RTEND   class=ENDDATA  align=2 public use16
segment _TEXT   class=CODE     align=2 public use16

group DGROUP HEADER CONST _DATA _BSS RTEND

segment RTEND
mm_data_end_mark:

segment _TEXT
global _mm_code_end
_mm_code_end:
        mov     ax, mm_code_end_mark
        ret

global _mm_data_end
_mm_data_end:
        mov     ax, mm_data_end_mark wrt DGROUP
        ret

mm_code_end_mark:
