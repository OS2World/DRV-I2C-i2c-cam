; SPDX-License-Identifier: GPL-2.0-only
; mm_lib.asm - DevHelp calls and 32-bit register access for I2CCAM$ (NASM, OMF).
; DevHelp wrappers follow the IBM Physical Device Driver Reference (AllocGDTSelector 2Dh, PhysToGDTSelector 2Eh,
; VerifyAccess 27h, Save_Message 3Dh) exactly as in the RTL88EU driver's rt_lib.asm.
        bits 16

segment HEADER  class=HEADER   align=2 public use16
segment CONST   class=CONST    align=2 public use16
segment _DATA   class=DATA     align=2 public use16
segment _BSS    class=BSS      align=2 public use16
segment RTEND   class=ENDDATA  align=2 public use16
segment _TEXT   class=CODE     align=2 public use16

group DGROUP HEADER CONST _DATA _BSS RTEND

extern _mm_devhelp

segment _TEXT

; USHORT mm_dh_verify(USHORT sel, USHORT len, USHORT off, UCHAR type)
global _mm_dh_verify
_mm_dh_verify:
        push    bp
        mov     bp, sp
        push    si
        push    di
        mov     ax, [bp+4]
        mov     cx, [bp+6]
        mov     di, [bp+8]
        mov     dh, [bp+10]
        mov     dl, 0x27
        call    far [_mm_devhelp]
        jc      .bad
        xor     ax, ax
        jmp     short .out
.bad:
        mov     ax, 1
.out:
        pop     di
        pop     si
        pop     bp
        ret

; USHORT mm_dh_alloc_gdt(USHORT *sel, USHORT count)
global _mm_dh_alloc_gdt
_mm_dh_alloc_gdt:
        push    bp
        mov     bp, sp
        push    si
        push    di
        push    es
        mov     ax, ds
        mov     es, ax
        mov     di, [bp+4]
        mov     cx, [bp+6]
        mov     dl, 0x2D
        call    far [_mm_devhelp]
        jc      .bad
        xor     ax, ax
        jmp     short .out
.bad:
        or      ax, ax
        jnz     .out
        mov     ax, 1
.out:
        pop     es
        pop     di
        pop     si
        pop     bp
        ret

; USHORT mm_dh_phys_to_gdt(ULONG phys, USHORT len, USHORT sel)
global _mm_dh_phys_to_gdt
_mm_dh_phys_to_gdt:
        push    bp
        mov     bp, sp
        push    si
        push    di
        mov     bx, [bp+4]
        mov     ax, [bp+6]
        mov     cx, [bp+8]
        mov     si, [bp+10]
        mov     dl, 0x2E
        call    far [_mm_devhelp]
        jc      .bad
        xor     ax, ax
        jmp     short .out
.bad:
        or      ax, ax
        jnz     .out
        mov     ax, 1
.out:
        pop     di
        pop     si
        pop     bp
        ret

; void mm_save_message(void *table)       Save_Message (3Dh): DS:SI = message table, BX = 0
global _mm_save_message
_mm_save_message:
        push    bp
        mov     bp, sp
        push    si
        push    di
        mov     si, [bp+4]
        xor     bx, bx
        mov     dl, 0x3D
        call    far [_mm_devhelp]
        pop     di
        pop     si
        pop     bp
        ret

; ULONG mm_rd32(USHORT sel, USHORT off): one 32-bit read through a GDT window; result in DX:AX
global _mm_rd32
_mm_rd32:
        push    bp
        mov     bp, sp
        push    es
        push    bx
        mov     ax, [bp+4]
        mov     es, ax
        mov     bx, [bp+6]
        mov     eax, [es:bx]
        mov     edx, eax
        shr     edx, 16
        pop     bx
        pop     es
        pop     bp
        ret

; void mm_wr32(USHORT sel, USHORT off, ULONG val): one 32-bit write, then a read back to flush it
global _mm_wr32
_mm_wr32:
        push    bp
        mov     bp, sp
        push    es
        push    bx
        mov     ax, [bp+4]
        mov     es, ax
        mov     bx, [bp+6]
        mov     eax, [bp+8]
        mov     [es:bx], eax
        mov     eax, [es:bx]
        pop     bx
        pop     es
        pop     bp
        ret

; void mm_push_cmds(USHORT sel, ULONG far *cmds, USHORT n): n 32-bit writes to IC_DATA_CMD (offset 0x10) of the window, one after the
; other with interrupts switched off, NO read-back (reading IC_DATA_CMD would remove a received byte).  Command bits only (& 0x7FF).
global _mm_push_cmds
_mm_push_cmds:
        push    bp
        mov     bp, sp
        push    es
        push    ds
        push    si
        pushf
        mov     ax, [bp+4]
        mov     es, ax
        lds     si, [bp+6]
        mov     cx, [bp+10]
        cli
.next:
        lodsd
        and     eax, 0x000007FF
        mov     [es:0x10], eax
        loop    .next
        popf
        pop     si
        pop     ds
        pop     es
        pop     bp
        ret

; USHORT mm_dh_alloc_phys(ULONG size, USHORT type, ULONG *phys)       AllocPhys (18h)
;   AX:BX = size, DH = 0 above 1 MB / 1 below 1 MB.  Returns 0 and *phys = AX:BX on success.
global _mm_dh_alloc_phys
_mm_dh_alloc_phys:
        push    bp
        mov     bp, sp
        push    si
        push    di
        mov     bx, [bp+4]
        mov     ax, [bp+6]
        mov     dh, [bp+8]
        mov     dl, 0x18
        call    far [_mm_devhelp]
        jc      .bad
        mov     si, [bp+10]
        mov     [si], bx
        mov     [si+2], ax
        xor     ax, ax
        jmp     short .out
.bad:
        or      ax, ax
        jnz     .out
        mov     ax, 1
.out:
        pop     di
        pop     si
        pop     bp
        ret
