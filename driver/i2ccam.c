/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * I2CCAM$ - physical window and capture-area driver for the Lenovo Miix 510-12ISK camera bring-up.
 * Copyright (C) 2026 the RTLUSBWifi / ArcaMiix experiment
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of version 2 of the
 * GNU General Public License as published by the Free Software Foundation.
 *
 * Why a driver: VMAN's VHMapVRAM can be used from a normal program only once per boot (a second process gets a
 * pointer that traps).  PhysToGDTSelector windows set up at INIT are valid for every process for the whole boot.
 *
 * Written from the IBM Physical Device Driver Reference (strategy commands, INIT, generic IOCtl, AllocGDTSelector,
 * PhysToGDTSelector, AllocPhys, VerifyAccess, Save_Message).
 *
 * SAFETY DESIGN
 *  - The physical addresses of the register windows are constants; a caller cannot choose another address.
 *  - Register writes are accepted only at the offsets listed in cio2_write_ok() / write_allowed().
 *  - The driver has NO check that it runs on a Lenovo Miix 510-12ISK: its windows are fixed physical addresses of that
 *    machine, so install it there only.  (A PCI-ID check at INIT was tried and stopped a real Miix from booting, cause not
 *    found; it was removed.)
 *  - DMA: the driver allocates ONE contiguous block (the "capture area": 1-4 frame buffers, each sized for the largest
 *    frame of 600 pages = 1600x1200 RAW10, plus one list-of-pointers page per buffer) with AllocPhys at boot and builds
 *    every DMA structure inside it itself.  The only values accepted for the CIO2 DMA registers are the ones computed
 *    from that block, so the CIO2 cannot be pointed at any other memory.  The frame size used (150, 390 or 600 pages) is
 *    chosen by the program at CAPINIT; two guard pages follow the last frame.
 *  - On CLOSE the driver stops the DMA channel and the port 0 / port 1 receivers if they were left running.
 *
 * CONFIG.SYS:  DEVICE=C:\I2CCAM.SYS [/V]     (/V prints one line at boot)
 */
#include "mm_os2dd.h"
#include "i2ccam.h"

#define MSG_REPLACEMENT_STRING  1178
static struct {
   USHORT id;
   USHORT count;
   PSZ    text;
} gMsg = { MSG_REPLACEMENT_STRING, 1, 0 };
static USHORT g_verbose;

static void say(PSZ s)
{
   gMsg.text = s;
   mm_save_message((void *)&gMsg);
}

/* The only physical memory this driver can touch (see i2ccam.h) */
static const ULONG g_phys[CC_NWIN] = { 0xE00AA000UL, 0xB1745000UL, 0xFDAC0000UL,
                                       0xB1710000UL, 0xE00A3000UL, 0xFED91000UL, 0xFED90000UL };
/* window length in bytes: the CIO2 register block spans 0x1800 bytes, the rest are one page */
static const USHORT g_len[CC_NWIN] = { 0x1000, 0x1000, 0x1000, 0x2000, 0x1000, 0x1000, 0x1000 };
static USHORT g_sel[CC_NWIN + 1];          /* the last selector is re-pointed into the capture area on demand */
static USHORT g_ready;

/* ---- capture area ----------------------------------------------------------------------------------------- */
static ULONG  g_cap_phys;                  /* 0 = no capture area */
static ULONG  g_cap_bytes;                 /* its size */
static USHORT g_nbuf;                      /* frame buffers in it */
static ULONG  g_frame0, g_guard;           /* offsets of buffer 0 and of the guard pages */
static ULONG  g_fpages = CAP_FRAME_PAGES;  /* pages per frame buffer in the current layout (150 = 800x600, 390 = 1280x960) */
static ULONG  g_cap_chunk = 0xFFFFFFFFUL;  /* 32 KB chunk currently mapped through g_sel[CC_NWIN] */
static USHORT g_armed;                     /* the CIO2 DMA channel was enabled and not yet stopped */

/* size of a capture area with nb frame buffers, by repeated addition (a 32-bit multiply would need the C runtime) */
static void cap_geometry(USHORT nb)
{
   USHORT j;

   g_frame0 = 0x3000UL + ((ULONG)nb << 12);
   g_guard = g_frame0;
   for (j = 0; j < nb; j++)
      g_guard += CAP_FRAME_BYTES_MAX;                    /* the area is sized for the largest frame */
   g_cap_bytes = g_guard + 0x2000UL;
}

static ULONG pfn_of(ULONG phys)
{
   return phys >> 12;
}

/* select the window onto the capture area that contains byte 'off'; returns the selector, g_cap_o = offset in it
 * (a global, not a pointer parameter: in this driver SS is not DS, so the address of a local is not a near pointer) */
static USHORT g_cap_o;

static USHORT cap_sel(ULONG off)
{
   ULONG chunk = off & 0xFFFF8000UL;
   ULONG left;
   USHORT len;

   if (chunk != g_cap_chunk) {
      left = g_cap_bytes - chunk;
      len = (left > 0x8000UL) ? (USHORT)0x8000 : (USHORT)left;
      if (mm_dh_phys_to_gdt(g_cap_phys + chunk, len, g_sel[CC_NWIN])) {
         g_cap_chunk = 0xFFFFFFFFUL;
         g_cap_o = 0;
         return 0;
      }
      g_cap_chunk = chunk;
   }
   g_cap_o = (USHORT)(off - chunk);
   return g_sel[CC_NWIN];
}

static void cap_wr32(ULONG off, ULONG val)
{
   USHORT s = cap_sel(off);

   if (s)
      mm_wr32(s, g_cap_o, val);
}

/* copy 'len' bytes of the capture area to a caller buffer (len <= 0x8000, already range checked) */
static void cap_read(ULONG off, USHORT len, UCHAR FAR *dst)
{
   USHORT o, s, n, i;

   while (len) {
      s = cap_sel(off);
      if (!s)
         return;
      o = g_cap_o;
      n = (USHORT)(0x8000 - o);
      if (n > len)
         n = len;
      for (i = 0; i < n; i++)
         dst[i] = *MKFP(s, o + i);
      dst += n;
      off += n;
      len -= n;
   }
}

/* Build every DMA structure inside the capture area (nothing outside it is touched), as the Linux ipu3-cio2 driver
 * does: a dummy page and dummy list of pointers; a FBPT of 32 buffer slots x 8 entries, all pointing at the dummy
 * frame; then the real buffers.  ring = 0: only slot 0 is real (buffer 0); ring = 1: slot i is buffer i % nb, so the
 * hardware cycles through the buffers while a program reads finished ones and re-arms their slots (CC_FN_CAPARM).
 * The frame areas are filled with 0xA5 so untouched bytes are visible afterwards, the guard pages with 0xDEADBEEF. */
static void cap_init(USHORT ring, ULONG fpages)
{
   ULONG pf_fbpt = pfn_of(g_cap_phys);
   ULONG pf_dpage = pf_fbpt + 1, pf_dlop = pf_fbpt + 2, pf_buf = pf_fbpt + (g_frame0 >> 12);
   ULONG o, base, i;
   USHORT k, slot, e;

   g_fpages = fpages;
   g_guard = g_frame0;                                   /* the guard pages follow the last buffer of THIS layout */
   for (k = 0; k < g_nbuf; k++)
      g_guard += fpages << 12;
   for (o = 0; o < g_frame0; o += 4)
      cap_wr32(o, 0);                                    /* FBPT, dummy page, dummy LOP, LOPs */
   for (i = 0; i < 1024UL; i++)
      cap_wr32(CAP_DUMMYLOP + (i << 2), pf_dpage);       /* every dummy LOP entry -> the dummy page */
   for (k = 0; k < g_nbuf; k++) {
      for (i = 0; i < 1024UL; i++)
         cap_wr32(CAP_LOP(k) + (i << 2), (i < g_fpages) ? (pf_buf + i) : pf_dpage);
      pf_buf += g_fpages;                         /* the next buffer's pages follow */
   }
   for (o = g_frame0; o < g_guard; o += 4)
      cap_wr32(o, 0xA5A5A5A5UL);
   for (o = g_guard; o < g_guard + 0x2000UL; o += 4)
      cap_wr32(o, 0xDEADBEEFUL);

   k = 0;
   for (slot = 0; slot < 32; slot++) {                   /* dummy frame in every slot */
      base = CAP_FBPT + ((ULONG)slot << 7);
      for (e = 0; e < 8; e++)
         cap_wr32(base + ((ULONG)e << 4) + 12, pf_dlop);        /* lop_page_addr of each entry */
      cap_wr32(base + 8, 0);                                    /* first_page_offset */
      cap_wr32(base + 16 + 8, 4095UL | (8192UL << 16));         /* last_page_available_bytes | num_of_pages */
      if (ring || slot == 0) {                                  /* a real buffer: entry 0 -> its list of pointers */
         cap_wr32(base + 12, pf_fbpt + (CAP_LOP(k) >> 12));
         cap_wr32(base + 16 + 8, 4095UL | (g_fpages << 16));
         if (ring && ++k >= g_nbuf)                             /* slot i -> buffer i % nb, without a division */
            k = 0;
      }
   }
   for (slot = 0; slot < 32; slot++)
      cap_wr32(CAP_FBPT + ((ULONG)slot << 7), 7UL);      /* VALID | IOC | IOS, written last */
}

/* give a finished slot back to the hardware: byte count cleared, VALID set last */
static void cap_arm_slot(USHORT slot)
{
   ULONG base = CAP_FBPT + ((ULONG)slot << 7);

   cap_wr32(base + 16 + 4, 0);
   cap_wr32(base, 7UL);
}

/* stop the DMA channel and the port 1 receiver (also used when a program closes the device) */
static void cap_emergency_stop(void)
{
   mm_wr32(g_sel[CC_WIN_CIO2], 0x0000, 0);               /* CSIRX_ENABLE port 0 */
   mm_wr32(g_sel[CC_WIN_CIO2], 0x0100, 0);               /* MIPIBE_ENABLE port 0 */
   mm_wr32(g_sel[CC_WIN_CIO2], 0x0400, 0);               /* CSIRX_ENABLE port 1 */
   mm_wr32(g_sel[CC_WIN_CIO2], 0x0500, 0);               /* MIPIBE_ENABLE port 1 */
   mm_wr32(g_sel[CC_WIN_CIO2], 0x1508, 0);               /* CDMAC0 channel 0: DMA off */
   mm_wr32(g_sel[CC_WIN_CIO2], 0x1420, 0);               /* INT_EN: no enables at all */
   g_armed = 0;
}

/* CIO2 register writes (window 3).  Only what the port-0 (rear, 2 lanes) and port-1 (front, 1 lane) receivers and one DMA channel need.
 * NOT writable: INT_EN bit 24 (the master PCI interrupt: the CIO2 shares IRQ 16 and nothing handles it), the DMA
 * channels 1-19, clock gating 0x1400, software reset 0x140C, ports 2 and 3. */
static USHORT cio2_write_ok(USHORT o, ULONG val)
{
   if (o == 0x1408)
      return val == 0x8UL || val == 0x4UL;                 /* D0I3C: leave / enter D0i3 */
   if (o < 0x800) {                                        /* port 0 (rear, 2 lanes) or port 1 (front, 1 lane) block */
      o &= 0x3FF;
      if (o == 0x000 || o == 0x004 || o == 0x01C || o == 0x020) return 1;   /* CSIRX enable, lanes, HS/LP status clear */
      if (o >= 0x024 && o <= 0x04B) return 1;              /* D-PHY delay counters (clock lane 0x24/0x28, data lanes) */
      if (o == 0x100 || o == 0x120 || o == 0x168) return 1;                  /* MIPI backend enable, force raw8, global LUT */
      if (o >= 0x108 && o <= 0x114) return 1;              /* COMP_FORMAT vc 0..3 */
      if (o >= 0x174 && o <= 0x1C4) return 1;              /* short/long packet LUT entries */
      if (o >= 0x300 && o <= 0x314) return 1;              /* port IRQ control block */
      return 0;
   }
   switch (o) {
   case 0x1008: case 0x100C:                               /* FB_HPLL_FREQ, ISCLK_RATIO */
   case 0x1414: case 0x1418:                               /* INT_STS, INT_STS_EXT_OE (write-1-to-clear) */
   case 0x1424: case 0x17E4: case 0x17E8:                  /* EXT_OE enable, EXT_IE status/enable */
   case 0x1464: case 0x1468:                               /* PBM watermarks */
   case 0x1700: case 0x1720: case 0x1724:                  /* port 0 pixel format, frame receive config, SID2BID */
   case 0x1730: case 0x1750: case 0x1754:                  /* port 1 pixel format, frame receive config, SID2BID */
      return 1;
   case 0x1420:                                            /* INT_EN: per-channel enables only, never the master bit 24 */
      return (val & 0x01000000UL) == 0;
   case 0x1474:                                            /* PBM_FOPN_ABORT: clear, or abort port 0 / port 1 */
      return val == 0 || val == 0x100UL || val == 0x1UL;
   case 0x1500:                                            /* CDMABA ch 0: ONLY the FBPT inside the capture area */
      return g_cap_phys != 0 && val == pfn_of(g_cap_phys);
   case 0x1508:                                            /* CDMAC0 ch 0: off, or the one enable value */
      return val == 0 || (g_cap_phys != 0 && val == CAP_CDMAC0);
   case 0x150C:                                            /* CDMAC1 ch 0 */
      return val == 0 || val == 0x10000UL;
   }
   return 0;
}

/* Writes: window 0 only the PCI Command register (0x04) and the PM control/status register (0x84);
 * window 1 only the DesignWare block (0x00-0xFC) and the LPSS reset register (0x204);
 * window 2 (GPIO pads): only the config DW0 of the six camera pads GPP_F1 (front reset, 0x408), GPP_F2 (front
 * clock enable, 0x410), GPP_F23 (front powerdown, 0x4B8), GPP_F0 (rear reset, 0x400), GPP_F3 (rear clock enable,
 * 0x418) and GPP_F13 (rear powerdown, 0x468), and only bit 0 (TX state = output level) may change.  The rear
 * power-enable pad F14 is never writable.
 * window 3 (CIO2 registers): see cio2_write_ok().  Window 4 (CIO2 PCI config): only COMMAND = 0x0006 or 0x0406.
 * Windows 5-6 (the two VT-d register blocks): READ-ONLY. */
static USHORT write_allowed(USHORT w, USHORT o, ULONG val)
{
   ULONG cur;

   if (w == CC_WIN_ECAM)  return o == 0x04 || o == 0x84;
   if (w == CC_WIN_I2C)   return o <= 0xFC || o == 0x204;
   if (w == CC_WIN_CIO2)  return cio2_write_ok(o, val);
   if (w == CC_WIN_CIO2CFG) return o == 0x04 && (val == 0x0006UL || val == 0x0406UL);  /* COMMAND: mem+busmaster, +/- INTx disable */
   if (w == CC_WIN_GPIOF) {
      if (o != 0x408 && o != 0x410 && o != 0x4B8 &&      /* front: F1, F2, F23 */
          o != 0x400 && o != 0x418 && o != 0x468)         /* rear:  F0, F3, F13 */
         return 0;
      cur = mm_rd32(g_sel[w], o);
      return ((cur ^ val) & 0xFFFFFFFEUL) == 0;
   }
   return 0;
}

static USHORT mm_ioctl(RP_GENIOCTL FAR *rp)
{
   CC_REQ FAR *q;
   USHORT w, o, len;
   ULONG off;

   if (rp->Category != CC_CATEGORY)
      return STERR | ERROR_I24_BAD_COMMAND;
   if (rp->ParmLen < sizeof(CC_REQ))
      return STERR | ERROR_I24_GEN_FAILURE;
   if (mm_dh_verify(SELECTOROF(rp->ParmPacket), sizeof(CC_REQ), OFFSETOF(rp->ParmPacket), VERIFY_READWRITE))
      return STERR | ERROR_I24_GEN_FAILURE;
   q = (CC_REQ FAR *)rp->ParmPacket;
   w = q->win;
   o = q->off;

   switch (rp->Function) {
   case CC_FN_INFO:
      q->val = CC_MAGIC;
      q->off = CC_VERSION;
      q->win = CC_NWIN;
      return 0;
   case CC_FN_RD32:
      if (!g_ready || w >= CC_NWIN || o > g_len[w] - 4 || (o & 3))
         return STERR | ERROR_I24_GEN_FAILURE;
      q->val = mm_rd32(g_sel[w], o);
      return 0;
   case CC_FN_WR32:
      if (!g_ready || w >= CC_NWIN || (o & 3) || !write_allowed(w, o, q->val))
         return STERR | ERROR_I24_GEN_FAILURE;
      mm_wr32(g_sel[w], o, q->val);
      if (w == CC_WIN_CIO2 && o == 0x1508)
         g_armed = (q->val != 0);
      return 0;
   case CC_FN_WRCMDS:                           /* off = number of command words (1..16); data packet = the words */
      if (!g_ready || o < 1 || o > 16 || rp->DataLen < (USHORT)(o * 4) ||
          mm_dh_verify(SELECTOROF(rp->DataPacket), (USHORT)(o * 4), OFFSETOF(rp->DataPacket), VERIFY_READWRITE))
         return STERR | ERROR_I24_GEN_FAILURE;
      mm_push_cmds(g_sel[CC_WIN_I2C], (ULONG FAR *)rp->DataPacket, o);
      return 0;
   case CC_FN_CAPINFO:
      q->val = g_cap_phys;
      q->off = (USHORT)(g_cap_bytes >> 12);
      q->win = (g_cap_phys != 0);
      return 0;
   case CC_FN_CAPINIT:
      if (!g_ready || !g_cap_phys || g_armed)
         return STERR | ERROR_I24_GEN_FAILURE;
      {
         ULONG fp = (q->off == 0) ? CAP_FRAME_PAGES : (ULONG)q->off;      /* pages per frame: 150, 390 or 600 only */

         if (fp != CAP_FRAME_PAGES && fp != CAP_FRAME_PAGES_MID && fp != CAP_FRAME_PAGES_MAX)
            return STERR | ERROR_I24_GEN_FAILURE;
         cap_init((USHORT)(q->val != 0), fp);
      }
      q->val = pfn_of(g_cap_phys);
      return 0;
   case CC_FN_CAPREAD:
      off = q->val;
      len = o;
      if (!g_cap_phys || len == 0 || len > 0x8000 || off >= g_cap_bytes || off + len > g_cap_bytes)
         return STERR | ERROR_I24_GEN_FAILURE;
      if (rp->DataLen < len ||
          mm_dh_verify(SELECTOROF(rp->DataPacket), len, OFFSETOF(rp->DataPacket), VERIFY_READWRITE))
         return STERR | ERROR_I24_GEN_FAILURE;
      cap_read(off, len, (UCHAR FAR *)rp->DataPacket);
      return 0;
   case CC_FN_CAPARM:
      if (!g_ready || !g_cap_phys || q->val > 31UL)
         return STERR | ERROR_I24_GEN_FAILURE;
      cap_arm_slot((USHORT)q->val);
      return 0;
   }
   return STERR | ERROR_I24_BAD_COMMAND;
}

static void parse_args(PSZ p)
{
   if (!p)
      return;
   while (*p) {
      if (*p == '/' && (p[1] & 0xDF) == 'V')
         g_verbose = 1;
      p++;
   }
}

/* INIT: set the windows up once and allocate the capture area; they stay valid for the whole session */
static void mm_init(RP_INIT FAR *rp)
{
   USHORT i;

   mm_devhelp = rp->p1.DevHlp;                 /* must precede any DevHelp call */
   parse_args(rp->Args);

   rp->Data1 = 0;
   rp->p1.End.CodeEnd = mm_code_end();         /* keep everything resident */
   rp->p1.End.DataEnd = mm_data_end();

   if (mm_dh_alloc_gdt(g_sel, CC_NWIN + 1)) {
      say("I2CCAM: not loaded: no GDT selectors.");
      rp->p1.End.CodeEnd = 0;
      rp->p1.End.DataEnd = 0;
      rp->rph.Status |= STDON | STERR | ERROR_I24_GEN_FAILURE;
      return;
   }
   for (i = 0; i < CC_NWIN; i++) {
      if (mm_dh_phys_to_gdt(g_phys[i], g_len[i], g_sel[i])) {
         say("I2CCAM: not loaded: PhysToGDTSelector failed.");
         rp->p1.End.CodeEnd = 0;
         rp->p1.End.DataEnd = 0;
         rp->rph.Status |= STDON | STERR | ERROR_I24_GEN_FAILURE;
         return;
      }
   }
   g_ready = 1;

   /* the capture area: one contiguous, page-aligned block above 1 MB, owned by this driver for the whole session;
    * four frame buffers if the block can be had, else fewer */
   g_cap_phys = 0;
   for (i = CAP_NBUF_MAX; i >= 1; i >>= 1) {
      cap_geometry(i);
      if (!mm_dh_alloc_phys(g_cap_bytes, 0, &g_cap_phys) && !(g_cap_phys & 0xFFFUL)) {
         g_nbuf = i;
         break;
      }
      g_cap_phys = 0;                          /* no capture area: register windows still work */
   }
   if (g_verbose) {
      if (g_nbuf == 4)      say("I2CCAM: 7 windows and a 4-frame capture area ready.");
      else if (g_nbuf == 2) say("I2CCAM: 7 windows and a 2-frame capture area ready.");
      else if (g_nbuf == 1) say("I2CCAM: 7 windows and a 1-frame capture area ready.");
      else                  say("I2CCAM: 7 windows ready; NO capture area.");
   }
   rp->rph.Status |= STDON;
}

void __cdecl mm_strategy(RPH FAR *rp)
{
   rp->Status = 0;
   switch (rp->Cmd) {
   case CMD_INIT:
      mm_init((RP_INIT FAR *)rp);
      break;
   case CMD_OPEN:
      rp->Status = STDON;
      break;
   case CMD_CLOSE:
      if (g_armed)
         cap_emergency_stop();                 /* a program died or exited with the DMA running */
      rp->Status = STDON;
      break;
   case CMD_GENIOCTL:
      rp->Status = STDON | mm_ioctl((RP_GENIOCTL FAR *)rp);
      break;
   default:
      rp->Status = STDON | STERR | ERROR_I24_BAD_COMMAND;
      break;
   }
}
