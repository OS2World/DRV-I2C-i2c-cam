/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * camcap.c - front camera capture through I2CCAM$ (see camcap.h).  Lifted from i2cprobe.c: the register values are the
 * facts of Linux drivers/media/i2c/ov2680.c (GPL-2.0) and ipu3-cio2.c, as recorded in ArcaMiix-ACPI\FINDINGS.md and
 * PHASE0-CIO2-REGMAP.md.
 */
#define INCL_DOSMODULEMGR
#define INCL_DOSDEVICES
#define INCL_DOSDEVIOCTL
#define INCL_DOSFILEMGR
#define INCL_DOSPROCESS
#define INCL_DOSMISC
#define INCL_DOSERRORS
#include <os2.h>

#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#include "i2ccam.h"
#include "camcap.h"

/* DesignWare I2C (I2C2 of the Miix) */
#define IC_CON        0x00
#define IC_TAR        0x04
#define IC_DATA_CMD   0x10
#define IC_FS_HCNT    0x1C
#define IC_FS_LCNT    0x20
#define IC_INTR_MASK  0x30
#define IC_RAW_INTR   0x34
#define IC_RX_TL      0x38
#define IC_TX_TL      0x3C
#define IC_CLR_TXABRT 0x54
#define IC_ENABLE     0x6C
#define IC_STATUS     0x70
#define IC_RXFLR      0x78
#define IC_SDA_HOLD   0x7C
#define IC_ENABLE_ST  0x9C
#define IC_COMP_TYPE  0xFC
#define LPSS_RESETS   0x204

#define GPIO_PAD_DW0(n)  (0x400 + 8 * (n))
#define PAD_F1   1
#define PAD_F2   2
#define PAD_F23  23
#define PAD_F0   0
#define PAD_F3   3
#define PAD_F13  13
#define PAD_F14  14

static HFILE hMM;
static int   g_nbuf;
static ULONG g_capPfn;
static int   pmOff = 0x80;
static char  g_err[200];
static FILE *g_logf;
static ULONG g_frames, g_skipped, g_restarts, g_dropped, g_copyMs, g_copyN;
static ULONG g_slot, g_prevFn;
static int   g_haveFn, g_running, g_i2cUp;
static ULONG g_exp, g_gain;
static ULONG g_lastFrameMs;
static unsigned g_drvver;
static int   g_w = 800, g_h = 600;                     /* picture size now: front 1600x1200, rear 1280x960 (or 800x600 in the small mode) */
static ULONG g_stride = 1024UL, g_fbytes = 614400UL, g_fpages = 150UL;
static int   g_small;                                  /* 1 = force the small 800x600 mode (rear: zoomed binned crop; front: binned) */
static int   g_pattern;                 /* test pattern instead of the picture (bring-up) */
static int   g_rear;                    /* 1 = rear camera (OV5648, I2C 0x36, CIO2 port 0, 2 lanes); 0 = front (OV2680, 0x10, port 1, 1 lane) */
#define SA          (g_rear ? 0x36 : 0x10)
#define PORT        (g_rear ? 0UL : 1UL)
#define P1          (0x400UL * PORT)    /* per-port register block (name kept from the front-only version) */
#define PXM         (0x30UL * PORT)     /* per-port offset of the pixel format / frame receive / SID2BID registers */

#define CAP_FRAME   CAP_FRAMES(g_nbuf)

static void geomUpdate(void)
{
    if (g_rear && !g_small)       { g_w = 1280; g_h = 960;  g_stride = 1664UL; g_fbytes = 1597440UL; g_fpages = 390UL; }
    else if (!g_rear && !g_small) { g_w = 1600; g_h = 1200; g_stride = 2048UL; g_fbytes = 2457600UL; g_fpages = 600UL; }
    else                                                { g_w = 800;  g_h = 600;  g_stride = 1024UL; g_fbytes = 614400UL;  g_fpages = 150UL; }
}

static void logmsg(const char *fmt, ...)
{
    va_list ap;

    if (!g_logf) return;
    va_start(ap, fmt); vfprintf(g_logf, fmt, ap); va_end(ap);
    fflush(g_logf);
}

static void seterr(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt); vsprintf(g_err, fmt, ap); va_end(ap);
    logmsg("ERROR: %s\n", g_err);
}

const char *cam_last_error(void) { return g_err; }
unsigned long cam_frames(void) { return g_frames; }
unsigned long cam_skipped(void) { return g_skipped; }
unsigned long cam_restarts(void) { return g_restarts; }
unsigned long cam_dropped(void) { return g_dropped; }
unsigned long cam_copy_ms_avg(void) { return g_copyN ? g_copyMs / g_copyN : 0; }

void cam_set_log(const char *file)
{
    if (g_logf) { fclose(g_logf); g_logf = NULL; }
    if (file) g_logf = fopen(file, "a");
}

static ULONG nowMs(void)
{
    ULONG t = 0;

    DosQuerySysInfo(QSV_MS_COUNT, QSV_MS_COUNT, &t, sizeof t);
    return t;
}

/* ---- I2CCAM$ windows ---- */
static ULONG mmr(USHORT win, USHORT off)
{
    CC_REQ q; ULONG lp = sizeof q, ld = 0, rc;

    q.win = win; q.off = off; q.val = 0;
    rc = DosDevIOCtl(hMM, CC_CATEGORY, CC_FN_RD32, &q, sizeof q, &lp, NULL, 0, &ld);
    if (rc) { seterr("read window %u offset 0x%X failed (rc %lu)", win, off, rc); return 0xFFFFFFFFUL; }
    return q.val;
}

static int mmw(USHORT win, USHORT off, ULONG v)
{
    CC_REQ q; ULONG lp = sizeof q, ld = 0, rc;

    q.win = win; q.off = off; q.val = v;
    rc = DosDevIOCtl(hMM, CC_CATEGORY, CC_FN_WR32, &q, sizeof q, &lp, NULL, 0, &ld);
    if (rc) { seterr("write window %u offset 0x%X failed (rc %lu)", win, off, rc); return -1; }
    return 0;
}

static ULONG cfgRd(ULONG off) { return mmr(CC_WIN_ECAM, (USHORT)off); }
static void  cfgWr(ULONG off, ULONG v) { mmw(CC_WIN_ECAM, (USHORT)off, v); (void)cfgRd(0); }
static ULONG ir(ULONG off) { return mmr(CC_WIN_I2C, (USHORT)off); }
static int   iw(ULONG off, ULONG v) { if (mmw(CC_WIN_I2C, (USHORT)off, v)) return -1; (void)ir(IC_ENABLE_ST); return 0; }
static void  cw(ULONG off, ULONG v) { mmw(CC_WIN_CIO2, (USHORT)off, v); }
static ULONG cr(ULONG off) { return mmr(CC_WIN_CIO2, (USHORT)off); }

static int capIo(USHORT fn, ULONG val, USHORT off, void *data, ULONG dlen, ULONG *outval, USHORT *outoff)
{
    CC_REQ q; ULONG lp = sizeof q, ld = dlen, rc;

    q.win = 0; q.off = off; q.val = val;
    rc = DosDevIOCtl(hMM, CC_CATEGORY, fn, &q, sizeof q, &lp, data, dlen, &ld);
    if (outval) *outval = q.val;
    if (outoff) *outoff = q.off;
    return (int)rc;
}

static int capRead(ULONG off, USHORT len, UCHAR *buf) { return capIo(CC_FN_CAPREAD, off, len, buf, len, NULL, NULL); }

/* ---- I2C2 controller ---- */
static int waitDisabled(void)
{
    int t;

    for (t = 0; t < 100; t++) { if (!(ir(IC_ENABLE_ST) & 1)) return 0; DosSleep(1); }
    return -1;
}

static void i2cInit(void)
{
    iw(IC_ENABLE, 0);
    waitDisabled();
    iw(IC_CON, 0x65);              /* master, fast speed, restart enable, slave disabled */
    iw(IC_FS_HCNT, 0x80);          /* firmware's 400 kHz counts */
    iw(IC_FS_LCNT, 0xA0);
    iw(IC_SDA_HOLD, 0x1E);
    iw(IC_INTR_MASK, 0);
    iw(IC_RX_TL, 0);
    iw(IC_TX_TL, 0);
}

static int i2cPowerUp(void)
{
    ULONG cmd;

    if ((cfgRd(pmOff) & 0xFF) != 0x01) { seterr("I2C2 has no power management capability at 0x%X", pmOff); return -1; }
    cmd = cfgRd(4) & 0xFFFF;
    cfgWr(pmOff + 4, (cfgRd(pmOff + 4) & 0xFFFF7FFCUL));          /* D0, same as _PS0 */
    DosSleep(10);
    cfgWr(0x04, (cmd & 0xFFFF) | 0x0006);                           /* memory + bus master */
    if (!(ir(LPSS_RESETS) & 3)) { iw(LPSS_RESETS, 3); DosSleep(10); }
    if (ir(IC_COMP_TYPE) != 0x44570140UL) { seterr("I2C2 does not answer as a DesignWare I2C (type 0x%lX)", ir(IC_COMP_TYPE)); return -1; }
    g_i2cUp = 1;
    return 0;
}

static void i2cPowerDown(void)
{
    ULONG cmd;

    if (!g_i2cUp) return;
    cmd = cfgRd(4) & 0xFFFF;
    iw(IC_ENABLE, 0);
    iw(LPSS_RESETS, 0);
    cfgWr(0x04, cmd & 0xFFF8);
    cfgWr(pmOff + 4, (cfgRd(pmOff + 4) & 0xFFFF7FFCUL) | 3);
    g_i2cUp = 0;
}

/* ---- camera pads (GPP_F): only bit 0 (output level) of F1, F2, F23 is written ---- */
static ULONG padLevel(int pad) { return mmr(CC_WIN_GPIOF, GPIO_PAD_DW0(pad)) & 1; }

static int padSet(int pad, int level)
{
    ULONG off = GPIO_PAD_DW0(pad), v = mmr(CC_WIN_GPIOF, off);

    v = level ? (v | 1UL) : (v & ~1UL);
    if (mmw(CC_WIN_GPIOF, off, v)) return -1;
    return (padLevel(pad) == (ULONG)level) ? 0 : -1;
}

/* ---- sensor ---- */
/* The controller ends a transfer when its command queue runs empty, so all the commands of a transfer must reach it without gaps
 * (a read cut short returns fewer bytes; a WRITE cut short would silently leave the sensor register wrong).  I2CCAM$ 0x0101 and later
 * takes them in one driver call with interrupts off (CC_FN_WRCMDS); with an older driver every command is one slow call. */
static int pushCmds(const ULONG *c, int n)
{
    int i;

    if (n < 1 || n > 16) return -4;
    if (g_drvver >= 0x0101) {
        ULONG pl, dl;
        CC_REQ pq;

        pq.win = CC_WIN_I2C; pq.off = (USHORT)n; pq.val = 0;
        pl = sizeof pq; dl = (ULONG)n * 4UL;
        return DosDevIOCtl(hMM, CC_CATEGORY, CC_FN_WRCMDS, &pq, sizeof pq, &pl, (PVOID)c, dl, &dl) ? -5 : 0;
    }
    for (i = 0; i < n; i++) iw(IC_DATA_CMD, c[i]);
    return 0;
}

static int sensorRead(int addr, USHORT reg, int n, UCHAR *buf)
{
    int t, i;
    ULONG cmds[16];

    iw(IC_ENABLE, 0);
    if (waitDisabled()) return -1;
    iw(IC_TAR, (ULONG)addr);
    iw(IC_ENABLE, 1);
    (void)ir(IC_CLR_TXABRT);
    cmds[0] = (ULONG)(reg >> 8);
    cmds[1] = (ULONG)(reg & 0xFF);
    for (i = 0; i < n; i++)
        cmds[2 + i] = 0x100UL | (i == 0 ? 0x400UL : 0) | (i == n - 1 ? 0x200UL : 0);
    if (pushCmds(cmds, n + 2)) return -4;
    for (t = 0; t < 100; t++) {
        if (ir(IC_RAW_INTR) & 0x40) { (void)ir(IC_CLR_TXABRT); return -2; }
        if (ir(IC_RXFLR) >= (ULONG)n) break;
        DosSleep(1);
    }
    if (t >= 100) return -3;
    for (i = 0; i < n; i++) buf[i] = (UCHAR)(ir(IC_DATA_CMD) & 0xFF);
    return 0;
}

static int sensorWrite(int addr, USHORT reg, const UCHAR *buf, int n)
{
    int t, i;
    ULONG cmds[16];

    iw(IC_ENABLE, 0);
    if (waitDisabled()) return -1;
    iw(IC_TAR, (ULONG)addr);
    iw(IC_ENABLE, 1);
    (void)ir(IC_CLR_TXABRT);
    cmds[0] = (ULONG)(reg >> 8);
    cmds[1] = (ULONG)(reg & 0xFF);
    for (i = 0; i < n; i++)
        cmds[2 + i] = (ULONG)buf[i] | (i == n - 1 ? 0x200UL : 0);
    if (pushCmds(cmds, n + 2)) return -4;
    for (t = 0; t < 100; t++) {
        if (ir(IC_RAW_INTR) & 0x40) { (void)ir(IC_CLR_TXABRT); return -2; }
        if ((ir(IC_STATUS) & 5) == 4) return 0;
        DosSleep(1);
    }
    return -3;
}

static int chipIdFront(void)
{
    UCHAR b[2];

    if (sensorRead(SA, 0x300A, 2, b)) return -1;
    return (b[0] == 0x26 && b[1] == 0x80) ? 0 : -1;
}

/* ---- focus motor (rear camera): Dongwoon DW9806B at I2C 0x0C, DW9807-style registers (Linux dw9807-vcm.c, GPL-2.0):
 * 0x02 control (0 = active, 1 = standby), 0x03/0x04 position MSB (2 bits) / LSB, 0x05 status (0 = ready). ---- */
#define VCM_ADDR 0x0C
static volatile LONG g_vcmTarget;
static LONG g_vcmCur;
static int  g_vcmOn;
static int  g_vcmMode = 1;                              /* 1 = DW9714-style two-byte word (this is what the Miix motor accepts); 0 = DW9807 registers (rejected, kept for tests) */
static int  g_vcmForce;                                 /* debugging: write the position even if the status register says busy */

static int rawWrite(int addr, const UCHAR *buf, int n)
{
    int t, i;
    ULONG cmds[16];

    iw(IC_ENABLE, 0);
    if (waitDisabled()) return -1;
    iw(IC_TAR, (ULONG)addr);
    iw(IC_ENABLE, 1);
    (void)ir(IC_CLR_TXABRT);
    for (i = 0; i < n; i++)
        cmds[i] = (ULONG)buf[i] | (i == n - 1 ? 0x200UL : 0);
    if (pushCmds(cmds, n)) return -4;
    for (t = 0; t < 100; t++) {
        if (ir(IC_RAW_INTR) & 0x40) { (void)ir(IC_CLR_TXABRT); return -2; }
        if ((ir(IC_STATUS) & 5) == 4) return 0;
        DosSleep(1);
    }
    return -3;
}

static int rawRead1(int addr, UCHAR reg, UCHAR *out)
{
    int t;
    ULONG cmds[2];

    iw(IC_ENABLE, 0);
    if (waitDisabled()) return -1;
    iw(IC_TAR, (ULONG)addr);
    iw(IC_ENABLE, 1);
    (void)ir(IC_CLR_TXABRT);
    cmds[0] = (ULONG)reg;
    cmds[1] = 0x100UL | 0x400UL | 0x200UL;
    if (pushCmds(cmds, 2)) return -4;
    for (t = 0; t < 100; t++) {
        if (ir(IC_RAW_INTR) & 0x40) { (void)ir(IC_CLR_TXABRT); return -2; }
        if (ir(IC_RXFLR) >= 1) break;
        DosSleep(1);
    }
    if (t >= 100) return -3;
    *out = (UCHAR)(ir(IC_DATA_CMD) & 0xFF);
    return 0;
}

static int vcmSetDac(LONG v, int wait)
{
    UCHAR st = 0xFF, b[3];
    int t;
    static int nlog;
    int rr;

    if (g_vcmMode == 1) {                                /* DW9714 style: [PD 0][flag 0][D9..D4] [D3..D0][slew 0] */
        if (v < 0) v = 0;
        if (v > 1023) v = 1023;
        b[0] = (UCHAR)((v >> 4) & 0x3F); b[1] = (UCHAR)((v & 0xF) << 4);
        rr = rawWrite(VCM_ADDR, b, 2);
        if (rr && nlog++ < 6) logmsg("focus motor write failed (%d)\n", rr);
        return rr;
    }

    for (t = 0; t < (wait ? 10 : 1); t++) {
        rr = rawRead1(VCM_ADDR, 0x05, &st);
        if (rr) { if (nlog++ < 6) logmsg("focus motor status read failed (%d)\n", rr); return -1; }
        if (!st) break;
        if (wait) DosSleep(1);
    }
    if (st && g_vcmForce) st = 0;
    if (st) { if (nlog++ < 6) logmsg("focus motor busy, status 0x%02X\n", st); return -2; }                                  /* busy */
    if (v < 0) v = 0;
    if (v > 1023) v = 1023;
    b[0] = 0x03; b[1] = (UCHAR)((v >> 8) & 3); b[2] = (UCHAR)(v & 0xFF);
    rr = rawWrite(VCM_ADDR, b, 3);
    if (rr && nlog++ < 6) logmsg("focus motor register write failed (%d)\n", rr);
    return rr;
}

static void vcmStart(void)
{
    static const UCHAR active[2] = { 0x02, 0x00 };

    g_vcmOn = 0;
    if (g_vcmMode == 0 && rawWrite(VCM_ADDR, active, 2)) { logmsg("focus motor did not answer\n"); return; }
    g_vcmCur = 0; g_vcmTarget = 0;
    g_vcmOn = 1;
    if (vcmSetDac(0, 1)) { logmsg("focus motor did not accept a position\n"); g_vcmOn = 0; return; }
    logmsg("focus motor active\n");
}

static void vcmService(void)                             /* called from the thread that reads frames: moves towards the target */
{
    LONG t = g_vcmTarget, d;

    if (!g_vcmOn || t == g_vcmCur) return;
    d = t - g_vcmCur;
    if (d > 48) d = 48;
    if (d < -48) d = -48;
    if (!vcmSetDac(g_vcmCur + d, 0)) g_vcmCur += d;
}

static void vcmStop(void)                                /* ramp down in steps of 16 every ms, then standby (like Linux) */
{
    static const UCHAR standby[2] = { 0x02, 0x01 };
    LONG v;

    if (!g_vcmOn) return;
    for (v = g_vcmCur - 16; v > 0; v -= 16) { vcmSetDac(v, 1); DosSleep(1); }
    vcmSetDac(0, 1);
    if (g_vcmMode == 1) { static const UCHAR pd[2] = { 0x80, 0x00 }; rawWrite(VCM_ADDR, pd, 2); }   /* power-down bit */
    else rawWrite(VCM_ADDR, standby, 2);
    g_vcmOn = 0;
    g_vcmCur = 0;
}

int  cam_vcm_read(int reg) { UCHAR v; return rawRead1(VCM_ADDR, (UCHAR)reg, &v) ? -1 : (int)v; }
void cam_vcm_force(int on) { g_vcmForce = on; }
void cam_vcm_mode(int m) { g_vcmMode = m; }
void cam_set_focus(long pos) { if (pos < 0) pos = 0; if (pos > 1023) pos = 1023; g_vcmTarget = pos; }
long cam_focus_pos(void)     { return g_vcmCur; }
int  cam_has_focus(void)     { return g_vcmOn; }

typedef struct { USHORT reg; UCHAR val; } REGVAL;

static const REGVAL ov2680_pll[] = { {0x3081, 0x00}, {0x3082, 0x45} };           /* multiplier 69 (16-bit) */
static const REGVAL ov2680_global[] = {
    {0x3016, 0x1c}, {0x3503, 0x03}, {0x3603, 0x39}, {0x3604, 0x24}, {0x3621, 0x37},
    {0x3701, 0x64}, {0x3705, 0x3c}, {0x370c, 0x50}, {0x370d, 0xc0}, {0x3718, 0x88},
    {0x3781, 0x80}, {0x3784, 0x0c}, {0x3789, 0x60}, {0x4000, 0x81}, {0x4008, 0x00},
    {0x4009, 0x03}, {0x4602, 0x02}, {0x481f, 0x36}, {0x4825, 0x36}, {0x5002, 0x30},
    {0x5708, 0x01}, {0x5780, 0x3e}, {0x5788, 0x02}, {0x578e, 0x08}, {0x578f, 0x0c},
    {0x5792, 0x00}
};
static const REGVAL ov2680_mode_1600x1200[] = {           /* full array window, no binning (Linux ov2680 UXGA 30 fps timing) */
    {0x370a, 0x21},
    {0x3800, 0x00}, {0x3801, 0x08}, {0x3802, 0x00}, {0x3803, 0x08},
    {0x3804, 0x06}, {0x3805, 0x47}, {0x3806, 0x04}, {0x3807, 0xb7},
    {0x3808, 0x06}, {0x3809, 0x40}, {0x380a, 0x04}, {0x380b, 0xb0},      /* output 1600x1200 */
    {0x380c, 0x06}, {0x380d, 0xa8},                                      /* HTS 1704 */
    {0x380e, 0x05}, {0x380f, 0x0e},                                      /* VTS 1294 (30 fps) */
    {0x3810, 0x00}, {0x3811, 0x00}, {0x3812, 0x00}, {0x3813, 0x00},
    {0x3814, 0x11}, {0x3815, 0x11},
    {0x5704, 0x06}, {0x5705, 0x40}, {0x5706, 0x04}, {0x5707, 0xb0},
    {0x3820, 0xc0}, {0x3821, 0x00},
    {0x3500, 0x00}, {0x3501, 0x25}, {0x3502, 0x80}
};
static const REGVAL ov2680_mode_800x600[] = {            /* binned: crop 1600x1200 at (8,8), output 800x600 */
    {0x370a, 0x23},
    {0x3800, 0x00}, {0x3801, 0x08}, {0x3802, 0x00}, {0x3803, 0x08},
    {0x3804, 0x06}, {0x3805, 0x47}, {0x3806, 0x04}, {0x3807, 0xb7},
    {0x3808, 0x03}, {0x3809, 0x20}, {0x380a, 0x02}, {0x380b, 0x58},
    {0x380c, 0x06}, {0x380d, 0xa8},                                      /* HTS 1704 */
    {0x380e, 0x05}, {0x380f, 0x0e},                                      /* VTS 1294 (30 fps) */
    {0x3810, 0x00}, {0x3811, 0x00}, {0x3812, 0x00}, {0x3813, 0x00},
    {0x3814, 0x31}, {0x3815, 0x31},
    {0x5704, 0x03}, {0x5705, 0x20}, {0x5706, 0x02}, {0x5707, 0x58},
    {0x3820, 0xc2}, {0x3821, 0x01},
    {0x3500, 0x00}, {0x3501, 0x25}, {0x3502, 0x80}
};

static int writeTable(const REGVAL *t, int n)
{
    int i, r;

    for (i = 0; i < n; i++) {
        UCHAR v = t[i].val;

        r = sensorWrite(SA, t[i].reg, &v, 1);
        if (r) { seterr("sensor register 0x%04X write failed (%d)", t[i].reg, r); return -1; }
    }
    return 0;
}

/* ---- rear camera OV5648: values from Linux drivers/media/i2c/ov5648.c (GPL-2.0), 800x600 binned/centred crop, 2 lanes,
 * RAW10.  The Miix feeds the sensor 19.2 MHz (Linux assumes 24 MHz), so PLL1 = 19.2 / 2 * 88 = 844.8 MHz (Linux: 840),
 * link 211.2 MHz; PLL2 = 19.2 / 2 * 21 = 201.6 MHz (Linux: 200). ---- */
static const REGVAL ov5648_init[] = {
    {0x3013, 0x00},                                      /* internal AVDD regulator on */
    {0x3f01, 0x0d}, {0x3f0f, 0xf5},                      /* PSRAM */
    {0x3001, 0x00}, {0x3002, 0x00}, {0x3011, 0x02},      /* pads as inputs, FREX off */
    {0x4800, 0x24}, {0x3018, 0x4c},                      /* MIPI: clock lane autogate, idle LP11; 2 lanes, enable */
    {0x5001, 0x01}, {0x5002, 0x41}, {0x5003, 0x0a}, {0x5004, 0x00}, {0x501f, 0x03}, {0x504b, 0x30},   /* ISP: AWB, window, binning */
    {0x3a00, 0x48},                                      /* AEC: debug bit, start select */
    {0x4001, 0x02}, {0x4002, 0x45}, {0x4004, 0x04},      /* black level calibration */
    {0x3503, 0x13}                                       /* manual exposure + manual gain, frame delay 1 */
};
static const REGVAL ov5648_pll[] = {
    {0x3034, 0x1a}, {0x3037, 0x02}, {0x3036, 0x58}, {0x3035, 0x21}, {0x3106, 0x05},   /* PLL1: 10 bit, pre 2, mul 88, sys 2, mipi 1 */
    {0x303d, 0x21}, {0x303b, 0x15}, {0x303c, 0x11}                           /* PLL2: pre 2, mul 21 */
};
static const REGVAL ov5648_mode_1280x960[] = {                              /* Linux mode 1280x960: whole array, binned 2x2, 30 fps */
    {0x3800, 0x00}, {0x3801, 0x10}, {0x3802, 0x00}, {0x3803, 0x06},          /* crop start x 16, y 6 */
    {0x3804, 0x0A}, {0x3805, 0x2F}, {0x3806, 0x07}, {0x3807, 0x9D},          /* crop end x 2607, y 1949 */
    {0x3808, 0x05}, {0x3809, 0x00}, {0x380a, 0x03}, {0x380b, 0xC0},          /* output 1280x960 */
    {0x380c, 0x07}, {0x380d, 0x78}, {0x380e, 0x05}, {0x380f, 0xD8},          /* HTS 1912, VTS 1496 */
    {0x3810, 0x00}, {0x3811, 0x08}, {0x3812, 0x00}, {0x3813, 0x06},          /* ISP offset 8, 6 */
    {0x3814, 0x31}, {0x3815, 0x31}
};
static const REGVAL ov5648_mode_800x600[] = {
    {0x3800, 0x01}, {0x3801, 0xF0}, {0x3802, 0x01}, {0x3803, 0x6E},          /* crop start x 496, y 366 */
    {0x3804, 0x08}, {0x3805, 0x4F}, {0x3806, 0x06}, {0x3807, 0x35},          /* crop end x 2127, y 1589 */
    {0x3808, 0x03}, {0x3809, 0x20}, {0x380a, 0x02}, {0x380b, 0x58},          /* output 800x600 */
    {0x380c, 0x07}, {0x380d, 0x78}, {0x380e, 0x05}, {0x380f, 0xD8},          /* HTS 1912, VTS 1496 */
    {0x3810, 0x00}, {0x3811, 0x08}, {0x3812, 0x00}, {0x3813, 0x06},          /* ISP offset 8, 6 */
    {0x3814, 0x31}, {0x3815, 0x31}                                           /* subsample increments */
};

static int sensorRmw(USHORT reg, UCHAR mask, UCHAR val)
{
    UCHAR b;

    if (sensorRead(SA, reg, 1, &b)) { seterr("sensor register 0x%04X read failed", reg); return -1; }
    b = (UCHAR)((b & ~mask) | (val & mask));
    if (sensorWrite(SA, reg, &b, 1)) { seterr("sensor register 0x%04X write failed", reg); return -1; }
    return 0;
}

static int ov5648Setup(void)
{
    UCHAR one = 1;

    if (sensorWrite(SA, 0x0103, &one, 1)) { seterr("OV5648 reset write failed"); return -1; }
    DosSleep(10);
    one = 0;
    sensorWrite(SA, 0x0100, &one, 1);
    if (writeTable(ov5648_init, (int)(sizeof ov5648_init / sizeof ov5648_init[0]))) return -1;
    if (sensorRmw(0x5000, 0x06, 0x06) || sensorRmw(0x4005, 0x02, 0x02)) return -1;
    if (g_w == 1280) { if (writeTable(ov5648_mode_1280x960, (int)(sizeof ov5648_mode_1280x960 / sizeof ov5648_mode_1280x960[0]))) return -1; }
    else if (writeTable(ov5648_mode_800x600, (int)(sizeof ov5648_mode_800x600 / sizeof ov5648_mode_800x600[0]))) return -1;
    if (writeTable(ov5648_pll, (int)(sizeof ov5648_pll / sizeof ov5648_pll[0]))) return -1;
    if (sensorRmw(0x3820, 0x41, 0x00) || sensorRmw(0x3821, 0x01, 0x01)) return -1;   /* no vertical binning, horizontal binning */
    if (sensorRmw(0x503d, 0x80, 0x00)) return -1;                                    /* test pattern off */
    return 0;
}

static int chipIdRear(void)
{
    UCHAR b[2];

    if (sensorRead(0x36, 0x300A, 2, b)) return -1;
    return (b[0] == 0x56 && b[1] == 0x48) ? 0 : -1;
}

static int sensorSetExposure(ULONG lines)          /* registers 0x3500-0x3502 hold lines << 4 */
{
    UCHAR b[3];
    ULONG v = lines << 4;

    b[0] = (UCHAR)((v >> 16) & 0xFF); b[1] = (UCHAR)((v >> 8) & 0xFF); b[2] = (UCHAR)(v & 0xFF);
    return sensorWrite(SA, 0x3500, b, 3);
}

static int sensorSetGain(ULONG g)                  /* registers 0x350A/0x350B, range 0..1023 */
{
    UCHAR b[2];

    b[0] = (UCHAR)((g >> 8) & 0x03); b[1] = (UCHAR)(g & 0xFF);
    return sensorWrite(SA, 0x350A, b, 2);
}

static volatile int  g_pendFlag;                        /* a change requested from another thread; applied by the thread that reads frames */
static volatile ULONG g_pendExp, g_pendGain;

static int applyExposureGain(unsigned long exp, unsigned long gain)
{
    if (exp < 1) exp = 1;
    if (exp > CAM_EXP_MAX) exp = CAM_EXP_MAX;
    if (gain < 16) gain = 16;
    if (gain > CAM_GAIN_MAX) gain = CAM_GAIN_MAX;
    if (sensorSetExposure(exp) || sensorSetGain(gain)) { seterr("exposure/gain write failed"); return -1; }
    g_exp = exp; g_gain = gain;
    return 0;
}

/* Exposure and gain are written to the sensor over I2C, and only the thread that calls cam_get_frame touches the I2C bus
 * (it also moves the lens): other threads just leave the request here. */
int cam_set_exposure_gain(unsigned long exp, unsigned long gain)
{
    g_pendExp = exp; g_pendGain = gain; g_pendFlag = 1;
    return 0;
}

/* ---- CIO2 receiver, port 1 (front camera, 1 lane, RAW10) ---- */
static void cio2RxConfigure(void)
{
    int i;

    mmw(CC_WIN_CIO2CFG, 0x04, 0x0406);                 /* mask PCI INTx first */
    cw(0x1408, 0x8);                                   /* leave D0i3 */
    cw(P1 + 0x24, 0);    cw(P1 + 0x28, g_rear ? 1217 : 1327);   /* clock lane: termen, settle (link 211.2 / 331.2 MHz) */
    cw(P1 + 0x2C, 0);    cw(P1 + 0x30, g_rear ? 1284 : 1312);   /* data lane 0: termen, settle */
    if (g_rear) { cw(P1 + 0x34, 0); cw(P1 + 0x38, 1284); }        /* data lane 1 */
    cw(P1 + 0x04, g_rear ? 2UL : 1UL);                           /* number of enabled data lanes */
    cw(0x1464, 4UL | (16UL << 8) | (21UL << 16));
    cw(0x1468, 40UL | (22UL << 8) | (2UL << 16) | (1UL << 24) | (1UL << 29));
    cw(P1 + 0x1C, 0xFF);  cw(P1 + 0x20, 0xFFFFFF);
    cw(0x1008, 0x2);      cw(0x100C, 0xC);
    for (i = 0; i < 4; i++)  cw(P1 + 0x174 + 4UL * i, 1);
    for (i = 0; i < 16; i++) cw(P1 + 0x184 + 4UL * i, 1);
    cw(P1 + 0x168, 1);
    cw(0x17E8, 0xFFFFFFFFUL);
    cw(P1 + 0x304, 0x3FFFF); cw(P1 + 0x310, 0x3FFFF);
    cw(P1 + 0x300, 0);       cw(P1 + 0x314, 0);
    cw(0x1424, 0x8F0FFFFFUL);
    cw(0x1700 + PXM, (1UL << 2));
    cw(P1 + 0x184, (0UL << 1) | (0UL << 5) | (0x2BUL << 7));
    cw(P1 + 0x108, 0);   cw(P1 + 0x120, 0);
    cw(0x1724 + PXM, 0);
    cw(P1 + 0x004, g_rear ? 2UL : 1UL);
    cw(0x1720 + PXM, (16UL << 3) | (1UL << 8) | (1UL << 9) | (1UL << 10));
    cw(P1 + 0x30C, 0x3FFFF);
    cw(0x1418, 0xFFFFFFFFUL); cw(0x17E4, 0xFFFFFFFFUL); cw(0x1414, 0xFFFFFFFFUL);
}

static void cio2RxEnable(void)
{
    cw(P1 + 0x100, 1);                                 /* MIPI backend first */
    cw(P1 + 0x000, 1);                                 /* then the CSI-2 receiver */
}

static void cio2RxStopDma(void)
{
    int t;

    cw(P1 + 0x000, 0);
    cw(P1 + 0x100, 0);
    cw(0x1508, 0);
    for (t = 0; t < 500; t++) { if (cr(0x1508) & 0x80000000UL) break; DosSleep(1); }
    cw(0x1720 + PXM, cr(0x1720 + PXM) | 4UL);
    cw(0x1474, g_rear ? 0x1UL : 0x100UL);
    DosSleep(5);
    cw(0x1474, 0);
    cw(0x1720 + PXM, (16UL << 3) | (1UL << 8) | (1UL << 9) | (1UL << 10));
    cw(0x1420, 0);
}

static void cio2RxDisable(void)
{
    int t;

    cw(P1 + 0x000, 0);
    cw(P1 + 0x100, 0);
    cw(0x1508, 0);
    for (t = 0; t < 2000; t++) { if (cr(0x1508) & 0x80000000UL) break; DosSleep(1); }
    cw(0x1720 + PXM, cr(0x1720 + PXM) | 4UL);
    cw(0x1474, g_rear ? 0x1UL : 0x100UL);
    DosSleep(5);
    cw(0x1474, 0);
    cw(0x1720 + PXM, (16UL << 3) | (1UL << 8) | (1UL << 9) | (1UL << 10));
    cw(0x1420, 0);
    cw(P1 + 0x304, 0);  cw(P1 + 0x310, 0);
    cw(P1 + 0x30C, 0x3FFFF); cw(0x1418, 0xFFFFFFFFUL); cw(0x17E4, 0xFFFFFFFFUL); cw(0x1414, 0xFFFFFFFFUL);
    cw(0x1408, 0x4);
    mmw(CC_WIN_CIO2CFG, 0x04, 0x0006);
}

/* ---- capture ring ---- */
static int capInit(int ring)
{
    ULONG phys = 0; USHORT pages = 0, rc;

    rc = (USHORT)capIo(CC_FN_CAPINFO, 0, 0, NULL, 0, &phys, &pages);
    if (rc || !phys) { seterr("the driver has no capture area"); return -1; }
    g_nbuf = (pages >= 5) ? (int)((pages - 5) / 601) : 0;
    if (g_nbuf < 1 || CAP_PAGESOF(g_nbuf) != pages) { seterr("unexpected capture area size: %u pages", pages); return -1; }
    if (ring && g_nbuf < 2) { seterr("ring mode needs at least 2 frame buffers (the driver has %d)", g_nbuf); return -1; }
    rc = (USHORT)capIo(CC_FN_CAPINIT, ring ? 1UL : 0UL, (USHORT)g_fpages, NULL, 0, &g_capPfn, NULL);
    if (rc) { seterr("CAPINIT failed (rc %u)", rc); return -1; }
    return 0;
}

static void capArm(void)
{
    cw(0x1420, 0x00001001UL);
    cw(0x1474, 0);
    cw(0x1500, g_capPfn);
    cw(0x1508, CAP_CDMAC0);
    cw(0x150C, 0x10000UL);
    cw(P1 + 0x30C, 0x3FFFF); cw(0x1418, 0xFFFFFFFFUL); cw(0x17E4, 0xFFFFFFFFUL); cw(0x1414, 0xFFFFFFFFUL);
}

static int streamStart(void)
{
    UCHAR sv0 = 0, sv1 = 1;

    sensorWrite(SA, 0x0100, &sv0, 1);                 /* stream off: the receiver must be enabled BEFORE the sensor starts */
    DosSleep(30);
    if (applyExposureGain(g_exp, g_gain)) return -1;
    if (capInit(1)) return -1;
    capArm();
    cio2RxEnable();
    sensorWrite(SA, 0x0100, &sv1, 1);
    g_slot = 0; g_haveFn = 0;
    g_lastFrameMs = nowMs();
    return 0;
}

static void streamStop(void)
{
    UCHAR sv0 = 0;

    sensorWrite(SA, 0x0100, &sv0, 1);
    cio2RxStopDma();
}

/* ---- public ---- */
int cam_open(void)
{
    ULONG action, rc;
    CC_REQ q; ULONG lp = sizeof q, ld = 0;
    ULONG cp = 0; USHORT cpg = 0;

    g_err[0] = 0;
    rc = DosOpen("I2CCAM$", &hMM, &action, 0, 0, OPEN_ACTION_OPEN_IF_EXISTS,
                 OPEN_ACCESS_READWRITE | OPEN_SHARE_DENYNONE | OPEN_FLAGS_FAIL_ON_ERROR, NULL);
    if (rc) { seterr("cannot open I2CCAM$ (rc %lu): is DEVICE=C:\\I2CCAM.SYS in CONFIG.SYS?", rc); return -1; }
    q.win = 0; q.off = 0; q.val = 0;
    rc = DosDevIOCtl(hMM, CC_CATEGORY, CC_FN_INFO, &q, sizeof q, &lp, NULL, 0, &ld);
    if (rc || q.val != CC_MAGIC) { seterr("I2CCAM$ does not answer (rc %lu)", rc); DosClose(hMM); hMM = 0; return -1; }
    g_drvver = q.off;
    geomUpdate();
    if (q.off < 0x0100) { seterr("I2CCAM$ is too old (version 0x%04X, need 0x0100)", q.off); DosClose(hMM); hMM = 0; return -1; }
    if (capIo(CC_FN_CAPINFO, 0, 0, NULL, 0, &cp, &cpg) || !cp || cpg < 5 + 2 * 151) {
        seterr("I2CCAM$ has no capture ring of at least 2 frames (%u pages)", cpg);
        DosClose(hMM); hMM = 0; return -1;
    }
    return 0;
}

void cam_close(void)
{
    if (g_running) cam_stop();
    if (hMM) { DosClose(hMM); hMM = 0; }
    if (g_logf) { fclose(g_logf); g_logf = NULL; }
}

void cam_select(int rear) { if (!g_running) { g_rear = rear ? 1 : 0; geomUpdate(); } }
void cam_set_small(int on) { if (!g_running) { g_small = on; geomUpdate(); } }
int  cam_width(void) { return g_w; }
int  cam_height(void) { return g_h; }
unsigned long cam_stride(void) { return g_stride; }
unsigned long cam_frame_bytes(void) { return g_fbytes; }
int  cam_is_rear(void)    { return g_rear; }
void cam_test_pattern(int on) { g_pattern = on; }

static void padsDown(void)
{
    if (g_rear) { padSet(PAD_F13, 0); padSet(PAD_F0, 0); padSet(PAD_F3, 0); }
    else        { padSet(PAD_F1, 0);  padSet(PAD_F2, 0); padSet(PAD_F23, 0); }
}

int cam_start(unsigned long exp, unsigned long gain)
{
    UCHAR v;
    int ok = 0;

    g_err[0] = 0;
    geomUpdate();
    g_frames = g_skipped = g_restarts = g_dropped = 0;
    g_exp = exp; g_gain = gain;
    g_pendFlag = 0;
    if (g_rear) {
        if (!padLevel(PAD_F14) || padLevel(PAD_F3) || padLevel(PAD_F0) || padLevel(PAD_F13)) {
            seterr("the rear camera pads are not in the powered-down state (is another program using the camera?)");
            return -1;
        }
    } else if (padLevel(PAD_F23) || padLevel(PAD_F2) || padLevel(PAD_F1)) {
        seterr("the camera pads are not in the powered-down state (is another program using the camera?)");
        return -1;
    }
    if (i2cPowerUp()) return -1;
    i2cInit();
    if (g_rear) {
        DosSleep(10);
        if (padSet(PAD_F3, 1)) { seterr("cannot enable the rear camera clock"); goto fail; }
        DosSleep(5);
        if (padSet(PAD_F0, 1) || padSet(PAD_F13, 1)) { seterr("cannot release the rear camera reset/power-down pins"); goto fail; }
        DosSleep(25);
        if (chipIdRear()) { seterr("the rear camera sensor (OV5648) did not answer"); goto fail; }
        cio2RxConfigure();
        if (ov5648Setup()) goto fail;
        if (g_pattern && sensorRmw(0x503d, 0x80, 0x80)) goto fail;
        vcmStart();
        if (streamStart()) goto fail;
        g_running = 1;
        logmsg("rear camera started: exposure %lu gain %lu, %d frame buffers\n", g_exp, g_gain, g_nbuf);
        return 0;
    }
    if (padSet(PAD_F23, 1)) { seterr("cannot release the camera power-down pin"); goto fail; }
    DosSleep(10);
    if (padSet(PAD_F2, 1)) { seterr("cannot enable the camera clock"); goto fail; }
    DosSleep(10);
    ok = !chipIdFront();
    if (!ok) {
        padSet(PAD_F1, 1);                                 /* fallback: release reset */
        DosSleep(10);
        ok = !chipIdFront();
    }
    if (!ok) { seterr("the front camera sensor (OV2680) did not answer"); goto fail; }
    cio2RxConfigure();
    if (writeTable(ov2680_pll, 2)) goto fail;
    if (writeTable(ov2680_global, (int)(sizeof ov2680_global / sizeof ov2680_global[0]))) goto fail;
    if (g_w == 1600) { if (writeTable(ov2680_mode_1600x1200, (int)(sizeof ov2680_mode_1600x1200 / sizeof ov2680_mode_1600x1200[0]))) goto fail; }
    else if (writeTable(ov2680_mode_800x600, (int)(sizeof ov2680_mode_800x600 / sizeof ov2680_mode_800x600[0]))) goto fail;
    if (sensorRead(SA, 0x5080, 1, &v)) goto fail;
    v = (UCHAR)(g_pattern ? (v | 0x80) : (v & ~0x80));      /* test pattern off: the real image */
    if (sensorWrite(SA, 0x5080, &v, 1)) goto fail;
    if (streamStart()) goto fail;
    g_running = 1;
    logmsg("camera started: exposure %lu gain %lu, %d frame buffers\n", g_exp, g_gain, g_nbuf);
    return 0;

fail:
    vcmStop();
    cio2RxDisable();
    padsDown();
    i2cPowerDown();
    return -1;
}

void cam_stop(void)
{
    if (!g_running) return;
    vcmStop();
    streamStop();
    cio2RxDisable();
    padsDown();
    i2cPowerDown();
    g_running = 0;
    logmsg("camera stopped: %lu frames, %lu skipped, %lu restarts\n", g_frames, g_skipped, g_restarts);
}

static int frameCopy(ULONG base, UCHAR *dst)
{
    ULONG o;

    for (o = 0; o < g_fbytes; o += 0x8000UL) {
        USHORT n = (USHORT)((g_fbytes - o > 0x8000UL) ? 0x8000UL : (g_fbytes - o));

        if (capRead(base + o, n, dst + o)) return -1;
    }
    return 0;
}

int cam_get_frame(unsigned char *buf, unsigned long timeout_ms)
{
    UCHAR h[32];
    ULONG t0 = nowMs(), tNow, ctrl, bytes, fn, rp, dist;
    int copied;

    if (!g_running) { seterr("the camera is not running"); return CAM_FRAME_FATAL; }
    vcmService();
    if (g_pendFlag) { g_pendFlag = 0; applyExposureGain(g_pendExp, g_pendGain); }
    for (;;) {
        tNow = nowMs();
        if (capRead(g_slot << 7, 32, h)) { seterr("cannot read the frame table"); return CAM_FRAME_FATAL; }
        ctrl = *(ULONG *)&h[0];
        if (ctrl & 1UL) {                                  /* the hardware has not finished this slot */
            if (tNow - g_lastFrameMs > 1500UL) {           /* no frame for 1.5 s: restart the pipeline */
                if (++g_restarts > 3) { seterr("the camera stopped delivering frames"); return CAM_FRAME_FATAL; }
                streamStop();
                if (streamStart()) return CAM_FRAME_FATAL;
            }
            if (tNow - t0 >= timeout_ms) return CAM_FRAME_WAIT;
            DosSleep(2);
            continue;
        }
        rp = cr(0x1504) & 0xFFUL;                          /* the slot the hardware is writing now */
        dist = (rp - g_slot) & 31UL;
        if (dist > 1UL && dist < 24UL) {                   /* we are behind: drop the old frames, take the newest finished one */
            ULONG newest = (rp - 1UL) & 31UL;

            while (g_slot != newest) {
                capIo(CC_FN_CAPARM, g_slot, 0, NULL, 0, NULL, NULL);
                g_slot = (g_slot + 1UL) & 31UL;
                g_dropped++;
            }
            continue;                                      /* re-read the header of the newest slot */
        }
        bytes = *(ULONG *)&h[20];
        fn = *(USHORT *)&h[6];
        if (g_haveFn && ((fn - g_prevFn) & 0xFFFFUL) != 1UL) { /* a gap in the frame numbers is counted by the caller as skipped */ }
        g_prevFn = fn; g_haveFn = 1;
        {
            ULONG tc = nowMs();

            copied = !frameCopy(CAP_FRAME + (g_slot & (ULONG)(g_nbuf - 1)) * g_fbytes, buf);
            g_copyMs += nowMs() - tc; g_copyN++;
        }
        rp = cr(0x1504) & 0xFFUL;                          /* the slot the hardware is working on now */
        dist = (rp - g_slot) & 31UL;
        capIo(CC_FN_CAPARM, g_slot, 0, NULL, 0, NULL, NULL);
        g_slot = (g_slot + 1) & 31UL;
        g_lastFrameMs = nowMs();
        if (!copied || bytes != g_fbytes || dist >= (ULONG)g_nbuf) { g_skipped++; return CAM_FRAME_SKIPPED; }
        g_frames++;
        return CAM_FRAME_OK;
    }
}
