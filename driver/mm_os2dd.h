/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mm_os2dd.h - OS/2 physical device driver definitions used by I2CCAM$.
 * Subset of the definitions of the RTL88EU driver (same project family), written from the IBM Physical Device
 * Driver Reference.  Compile with structure packing 1 (wcc -zp1) and -zu (SS is not DS in a driver).
 */
#ifndef MM_OS2DD_H
#define MM_OS2DD_H

typedef unsigned char   UCHAR;
typedef unsigned short  USHORT;
typedef unsigned long   ULONG;
#define FAR             __far
typedef void FAR        *PVOID;
typedef char FAR        *PSZ;
#define SELECTOROF(p)   (((USHORT FAR *)&(p))[1])
#define OFFSETOF(p)     (((USHORT FAR *)&(p))[0])

#pragma pack(push, 1)
typedef struct { UCHAR Len; UCHAR Unit; UCHAR Cmd; USHORT Status; ULONG Reserved; ULONG Link; } RPH;
typedef struct {
   RPH    rph;
   UCHAR  Data1;
   union { ULONG DevHlp; struct { USHORT CodeEnd; USHORT DataEnd; } End; } p1;
   PSZ    Args;
   UCHAR  Data2;
} RP_INIT;
typedef struct {
   RPH    rph;
   UCHAR  Category;
   UCHAR  Function;
   PVOID  ParmPacket;
   PVOID  DataPacket;
   USHORT sfn;
   USHORT ParmLen;
   USHORT DataLen;
} RP_GENIOCTL;
#pragma pack(pop)

#define CMD_INIT          0x00
#define CMD_OPEN          0x0D
#define CMD_CLOSE         0x0E
#define CMD_GENIOCTL      0x10

#define STDON             0x0100
#define STERR             0x8000
#define ERROR_I24_BAD_COMMAND  0x0003
#define ERROR_I24_GEN_FAILURE  0x000C

#define VERIFY_READWRITE        1
#define MKFP(sel, off)  ((UCHAR FAR *)(((ULONG)(USHORT)(sel) << 16) | (USHORT)(off)))

extern ULONG  mm_devhelp;                                       /* DevHelp entry point (far), set from INIT */
extern USHORT __cdecl mm_dh_verify(USHORT sel, USHORT len, USHORT off, UCHAR type);   /* 0 = access ok */
extern USHORT __cdecl mm_dh_alloc_gdt(USHORT *sel, USHORT count);                    /* 0 = ok */
extern USHORT __cdecl mm_dh_phys_to_gdt(ULONG phys, USHORT len, USHORT sel);        /* 0 = ok */
extern USHORT __cdecl mm_dh_alloc_phys(ULONG size, USHORT type, ULONG *phys);        /* 0 = ok */
extern void   __cdecl mm_save_message(void *table);
extern ULONG  __cdecl mm_rd32(USHORT sel, USHORT off);
extern void   __cdecl mm_wr32(USHORT sel, USHORT off, ULONG val);
extern void   __cdecl mm_push_cmds(USHORT sel, ULONG FAR *cmds, USHORT n);   /* n writes to IC_DATA_CMD, interrupts off, no read-back */
extern USHORT __cdecl mm_code_end(void);
extern USHORT __cdecl mm_data_end(void);

#endif
