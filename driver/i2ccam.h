/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * i2ccam.h - IOCtl protocol of I2CCAM$ (shared by the driver and its test programs).
 *
 * I2CCAM$ maps three fixed 4 KB physical windows of the Lenovo Miix 510-12ISK (Skylake-LP) at boot and gives
 * 32-bit read/write access to them through DosDevIOCtl category 0xB3.  Nothing else can be reached: the
 * addresses are compiled into the driver, and writes are limited to the offsets listed in i2ccam.c.
 *
 *   window 0  0xE00AA000  PCI config space (ECAM) of 00:15.2, Serial IO I2C #2
 *   window 1  0xB1745000  BAR0 of that controller (DesignWare I2C + LPSS private registers)
 *   window 2  0xFDAC0000  GPIO community 0xAC (GPP_F pads of the cameras); writes only to the output level (bit 0)
 *             of the config DW0 of the camera pads F0-F3, F13, F23 (not F14)
 */
#ifndef I2CCAM_H
#define I2CCAM_H

#define CC_CATEGORY   0xB5
#define CC_FN_INFO    1          /* val = CC_MAGIC, off = CC_VERSION, win = number of windows */
#define CC_FN_RD32    2          /* in: win, off      out: val */
#define CC_FN_WR32    3          /* in: win, off, val */

#define CC_FN_CAPINFO 4          /* out: val = physical base of the capture area (0 = none), off = pages */
#define CC_FN_CAPINIT 5          /* in: val = 0 slot 0 only is a real buffer (single frame), 1 = ring (slot i -> buffer i % nb);
                                    builds the DMA structures + fill pattern in the capture area; out: val = FBPT page frame */
#define CC_FN_CAPREAD 6          /* in: val = byte offset into the capture area, off = length (<= 0x8000); data packet = output */
#define CC_FN_CAPARM  7          /* in: val = FBPT slot 0..31: clear its byte count and set VALID|IOC|IOS again (re-arm after reading) */
#define CC_FN_WRCMDS  8          /* (version 0x0101+)  in: parameter off = n (1..16); the DATA packet = n ULONGs: command words for IC_DATA_CMD of
                                    I2C2, written one after the other with interrupts off and no read-back, so the commands of a transfer
                                    reach the controller without gaps (it ends a transfer when its command queue runs empty) */

/* Capture area: ONE contiguous physical block allocated by the driver at boot (AllocPhys).  The CIO2 can be pointed at
 * nothing else (the driver only accepts the DMA register values computed from this block).
 * It holds nb frame buffers (nb = 4, or fewer if the big block cannot be had; CAPINFO returns the page count,
 * nb = (pages - 5) / 151).  With nb = 1 the layout is the one of driver versions up to 0x0106. */
#define CAP_FBPT      0x0000UL   /* frame buffer pointer table, 4 KB: 32 slots x 8 entries x 16 bytes */
#define CAP_DUMMYPG   0x1000UL   /* dummy page */
#define CAP_DUMMYLOP  0x2000UL   /* dummy list of pointers (all entries -> dummy page) */
#define CAP_LOP(k)    (0x3000UL + ((ULONG)(k) << 12))       /* list of pointers of buffer k (150 frame pages) */
#define CAP_FRAME_PAGES 150UL     /* default frame: 800x600 */
#define CAP_FRAME_PAGES_MID 390UL /* 1280x960 */
#define CAP_FRAME_PAGES_MAX 600UL /* largest frame: 1280x960 RAW10 packed = 1664 B/line * 960 = 1,597,440 bytes; CAPINIT "off" = pages per frame (0/150 or 390), 0x0109+ */
#define CAP_FRAME_BYTES_MAX 0x258000UL   /* 1600x1200 RAW10 packed = 2048 B/line * 1200 = 2,457,600 bytes = 600 pages */
#define CAP_FRAME_BYTES 0x96000UL  /* 800x600 RAW10 packed = 1024 B/line * 600 = 614400 bytes = 150 pages */
#define CAP_NBUF_MAX  4
#define CAP_FRAMES(nb) (0x3000UL + ((ULONG)(nb) << 12))     /* offset of buffer 0 */
#define CAP_GUARDOF(nb) (CAP_FRAMES(nb) + (ULONG)(nb) * CAP_FRAME_BYTES)   /* two guard pages follow the last buffer */
#define CAP_BYTESOF(nb) (CAP_GUARDOF(nb) + 0x2000UL)
#define CAP_PAGESOF(nb) (5UL + 601UL * (ULONG)(nb))           /* every buffer is sized for the largest frame (600 pages) plus its list of pointers */
#define CAP_CDMAC0    0xDC00021FUL   /* the only DMA enable value accepted: 32 buffers, width 2, FS/FE intr, EN, HALTED */

#define CC_NWIN       7
#define CC_WIN_ECAM   0
#define CC_WIN_I2C    1
#define CC_WIN_GPIOF  2
#define CC_WIN_CIO2   3          /* BAR0 of CIO2 (PCI 00:14.3) 0xB1710000, 8 KB; writes limited (port 1 receiver set-up, D0I3C), see i2ccam.c */
#define CC_WIN_CIO2CFG 4         /* ECAM config page of 00:14.3, READ-ONLY */
#define CC_WIN_VTD1   5          /* VT-d DRHD #1 registers 0xFED91000 (all PCI devices but the GPU), READ-ONLY */
#define CC_WIN_VTD0   6          /* VT-d DRHD #0 registers 0xFED90000 (GPU only), READ-ONLY */

#define CC_MAGIC      0x314D4143UL      /* "CAM1" */
#define CC_VERSION    0x0101

#pragma pack(push, 1)
typedef struct {
   unsigned short win;
   unsigned short off;
   unsigned long  val;
} CC_REQ;                                  /* 8 bytes; the parameter packet of every call */
#pragma pack(pop)

#endif
