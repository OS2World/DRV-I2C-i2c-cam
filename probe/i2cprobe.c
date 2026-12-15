/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * i2cprobe.c - Lenovo Miix 510-12ISK (Skylake-LP) I2C2 / camera-GPIO probe.
 * MIIX-CAMERA project, Stage B.  See ..\PLAN.md and Documents\...\ArcaMiix-ACPI\FINDINGS.md.
 *
 * A ring-3 program that talks to the I2CCAM$ driver (..\miixmem).  The first version mapped memory with
 * VMAN's VHMapVRAM like GRADD-INTEL\mmprobe, but that works only once per boot (a second run traps).
 *
 * Modes
 *   i2cprobe          READ-ONLY.  PCI identity/power state of 00:15.2 (Serial IO I2C2),
 *                     the GPP_F pads of the camera pins (host ownership + pad DW0/DW1),
 *                     and - only if I2C2 is already powered - its DesignWare ID registers.
 *   i2cprobe up       Powers I2C2 (PCI D0 + memory/bus master), releases the LPSS reset,
 *                     checks the DesignWare ID, programs 400 kHz timing, scans 0x08..0x77.
 *                     Writes ONLY: PCI Command + PM control of 00:15.2, LPSS reset register
 *                     (BAR0+0x204) and DesignWare registers of I2C2.  NEVER the GPIO pads.
 *   i2cprobe down     Puts I2C2 back (controller disabled, reset asserted, D3hot, Command=0).
 *
 * Addresses come from the ACPI tables (see FINDINGS.md):
 *   config space of I2C2 = ECAM 0xE0000000 + (0x15<<15) + (2<<12) = 0xE00AA000
 *   I2C2 BAR0 = 0xB1745000 (read from PCI config, not assumed), GPP_F = 0xFDAC0000.
 * Log: i2cprobe.log (flushed after every line, so a trap shows the last step).
 *
 * VMAN's VH* helpers are IBM _Optlink: same wrappers as mmprobe.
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
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "i2ccam.h"

/* the capture area holds g_nbuf frame buffers (known after capInit); the single-frame modes use buffer 0 */
static int g_nbuf = 1;
#define CAP_FRAME   CAP_FRAMES(g_nbuf)
#define CAP_GUARD   CAP_GUARDOF(g_nbuf)
#define CAP_BYTES   CAP_BYTESOF(g_nbuf)

/* ---- OEMHLP$ PCI read (config WRITE is done through the mapped ECAM page) --- */
#define OEMHLP_CATEGORY      0x80
#define OEMHLP_PCI_CALL      0x0B
#define PCI_SUB_READCONFIG   3
#pragma pack(1)
typedef struct { UCHAR sub, bus, devfunc, reg, size; }     PREAD;
typedef struct { UCHAR rc; ULONG data; }                   DREAD;
#pragma pack()

#define PCI_BUS   0
#define PCI_DEVFN ((0x15 << 3) | 2)          /* 00:15.2 = Serial IO I2C #2 */
#define ECAM_BASE 0xE0000000UL
#define ECAM_I2C2 (ECAM_BASE + (0x15UL << 15) + (2UL << 12))   /* 0xE00AA000 */
#define GPIO_F    0xFDAC0000UL               /* community 0xAC, SBRG 0xFD000000 */

/* GPP_F pad registers: DW0 = 0x400 + 8n, DW1 = +4; host software ownership at 0xD0 */
#define GPIO_HOSTSW_OWN  0xD0
#define PAD_DW0(n)       (0x400 + 8 * (n))

/* DesignWare I2C */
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
#define IC_TXFLR      0x74
#define IC_RXFLR      0x78
#define IC_SDA_HOLD   0x7C
#define IC_TXABRT_SRC 0x80
#define IC_ENABLE_ST  0x9C
#define IC_COMP_PARAM 0xF4
#define IC_COMP_VER   0xF8
#define IC_COMP_TYPE  0xFC
#define LPSS_CLKPARAM 0x200
#define LPSS_RESETS   0x204

static FILE *logf;
static void out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    if (logf) { va_start(ap, fmt); vfprintf(logf, fmt, ap); va_end(ap); fflush(logf); }
    fflush(stdout);
}

static HFILE hOem;
static ULONG pciRead(UCHAR reg, ULONG *val)
{
    PREAD p; DREAD d; ULONG lp = sizeof p, ld = sizeof d, rc;
    p.sub = PCI_SUB_READCONFIG; p.bus = PCI_BUS; p.devfunc = PCI_DEVFN; p.reg = reg; p.size = 4;
    memset(&d, 0, sizeof d);
    rc = DosDevIOCtl(hOem, OEMHLP_CATEGORY, OEMHLP_PCI_CALL, &p, sizeof p, &lp, &d, sizeof d, &ld);
    if (rc) return rc;
    if (d.rc) return 0x1000 | d.rc;
    *val = d.data;
    return 0;
}

static HFILE hMM;

/* 32-bit read/write of one of the three I2CCAM$ windows */
static ULONG mmr(USHORT win, USHORT off)
{
    CC_REQ q; ULONG lp = sizeof q, ld = 0, rc;
    q.win = win; q.off = off; q.val = 0;
    rc = DosDevIOCtl(hMM, CC_CATEGORY, CC_FN_RD32, &q, sizeof q, &lp, NULL, 0, &ld);
    if (rc) { out("  !! read win %u off 0x%X failed rc=%lu\n", win, off, rc); return 0xFFFFFFFFUL; }
    return q.val;
}
static int mmw(USHORT win, USHORT off, ULONG v)
{
    CC_REQ q; ULONG lp = sizeof q, ld = 0, rc;
    q.win = win; q.off = off; q.val = v;
    rc = DosDevIOCtl(hMM, CC_CATEGORY, CC_FN_WR32, &q, sizeof q, &lp, NULL, 0, &ld);
    if (rc) { out("  !! write win %u off 0x%X failed rc=%lu\n", win, off, rc); return -1; }
    return 0;
}

static ULONG cfgRd(ULONG off) { return mmr(CC_WIN_ECAM, (USHORT)off); }
static void  cfgWr(ULONG off, ULONG v)
{
    mmw(CC_WIN_ECAM, (USHORT)off, v);
    (void)cfgRd(0);                                  /* read back to flush */
}

static ULONG ir(ULONG off) { return mmr(CC_WIN_I2C, (USHORT)off); }
static int iw(ULONG off, ULONG v)
{
    if (mmw(CC_WIN_I2C, (USHORT)off, v)) return -1;
    (void)ir(IC_ENABLE_ST);
    return 0;
}

static int pmOff;                                    /* PM capability offset found in config space */

static void showCfg(void)
{
    ULONG v, id, cmd, bar0, bar1, cap, hdr;
    int n;
    pciRead(0x00, &id);  pciRead(0x04, &cmd);  pciRead(0x10, &bar0);  pciRead(0x14, &bar1);
    out("  OEMHLP: id %04lX:%04lX  COMMAND 0x%04lX  BAR0 0x%08lX BAR1 0x%08lX\n",
        id & 0xFFFF, id >> 16, cmd & 0xFFFF, bar0, bar1);
    out("  ECAM:   id %04lX:%04lX  COMMAND 0x%04lX  BAR0 0x%08lX BAR1 0x%08lX   %s\n",
        cfgRd(0) & 0xFFFF, cfgRd(0) >> 16, cfgRd(4) & 0xFFFF, cfgRd(0x10), cfgRd(0x14),
        (cfgRd(0) == id && cfgRd(4) == cmd && cfgRd(0x10) == bar0) ? "(matches OEMHLP)" : "!! MISMATCH");
    pciRead(0x34, &hdr);
    cap = hdr & 0xFF;
    pmOff = 0;
    for (n = 0; cap >= 0x40 && n < 16; n++) {
        pciRead((UCHAR)cap, &v);
        out("  capability id 0x%02lX at 0x%02lX (next 0x%02lX)\n", v & 0xFF, cap, (v >> 8) & 0xFF);
        if ((v & 0xFF) == 0x01) pmOff = (int)cap;
        cap = (v >> 8) & 0xFF;
    }
    if (pmOff) {
        pciRead((UCHAR)(pmOff + 4), &v);
        out("  PM control/status @0x%02X = 0x%08lX  => power state D%lu\n", pmOff + 4, v, v & 3);
    } else out("  no PM capability found\n");
}

static void showPads(void)
{
    static const struct { int pad; const char *name; } pads[] = {
        {1,  "F1  front reset"}, {2,  "F2  front clk-enable"}, {23, "F23 front powerdown"},
        {0,  "F0  rear  reset"}, {3,  "F3  rear  clk-enable"}, {13, "F13 rear  powerdown"},
        {14, "F14 rear  power-enable"} };
    ULONG own = mmr(CC_WIN_GPIOF, GPIO_HOSTSW_OWN);
    int i;
    out("  GPP_F HOSTSW_OWN (0x%X) = 0x%08lX  (bit n = pad Fn owned by host software)\n", GPIO_HOSTSW_OWN, own);
    for (i = 0; i < 7; i++) {
        ULONG dw0 = mmr(CC_WIN_GPIOF, PAD_DW0(pads[i].pad));
        ULONG dw1 = mmr(CC_WIN_GPIOF, PAD_DW0(pads[i].pad) + 4);
        out("    %-22s DW0 0x%08lX DW1 0x%08lX | mode %lu, tx-dis %lu, rx-dis %lu, TXSTATE %lu, RXSTATE %lu, host-own %lu\n",
            pads[i].name, dw0, dw1, (dw0 >> 10) & 7, (dw0 >> 8) & 1, (dw0 >> 9) & 1, dw0 & 1, (dw0 >> 1) & 1,
            (own >> pads[i].pad) & 1);
    }
}

static void showI2c(void)
{
    out("  IC_COMP_TYPE  = 0x%08lX  (DesignWare I2C: 0x44570140)\n", ir(IC_COMP_TYPE));
    out("  IC_COMP_VER   = 0x%08lX   IC_COMP_PARAM_1 = 0x%08lX\n", ir(IC_COMP_VER), ir(IC_COMP_PARAM));
    out("  IC_ENABLE     = 0x%08lX   IC_ENABLE_STATUS = 0x%08lX   IC_STATUS = 0x%08lX\n",
        ir(IC_ENABLE), ir(IC_ENABLE_ST), ir(IC_STATUS));
    out("  LPSS CLOCK_PARAMS(+0x200) = 0x%08lX   RESETS(+0x204) = 0x%08lX\n", ir(LPSS_CLKPARAM), ir(LPSS_RESETS));
}

static int waitDisabled(void)
{
    int t;
    for (t = 0; t < 100; t++) { if (!(ir(IC_ENABLE_ST) & 1)) return 0; DosSleep(1); }
    return -1;
}

static void i2cInit(void)
{
    iw(IC_ENABLE, 0);
    if (waitDisabled()) out("  !! controller did not disable\n");
    iw(IC_CON, 0x65);              /* master, fast speed, restart enable, slave disabled */
    iw(IC_FS_HCNT, 0x80);          /* firmware's 400 kHz counts (GNVS FMHI/FMLI/FMDI) */
    iw(IC_FS_LCNT, 0xA0);
    iw(IC_SDA_HOLD, 0x1E);
    iw(IC_INTR_MASK, 0);
    iw(IC_RX_TL, 0);
    iw(IC_TX_TL, 0);
}

/* one 1-byte read at 'addr' (7-bit).  returns 1 = ACK, 0 = NACK/abort, -1 = timeout */
static int probeAddr(int addr, ULONG *abrt, ULONG *data)
{
    int t;
    iw(IC_ENABLE, 0);
    if (waitDisabled()) return -1;
    iw(IC_TAR, (ULONG)addr);
    iw(IC_ENABLE, 1);
    (void)ir(IC_CLR_TXABRT);
    iw(IC_DATA_CMD, 0x300);        /* read + STOP */
    for (t = 0; t < 100; t++) {
        if (ir(IC_RAW_INTR) & 0x40) { *abrt = ir(IC_TXABRT_SRC); (void)ir(IC_CLR_TXABRT); return 0; }
        if (ir(IC_RXFLR)) { *data = ir(IC_DATA_CMD) & 0xFF; return 1; }
        DosSleep(1);
    }
    return -1;
}

static void doScan(void)
{
    int a, found = 0, tmo = 0;
    ULONG abrt = 0, data = 0, firstAbrt = 0;
    out("\n== scan 0x08..0x77 (1-byte read) ==\n");
    i2cInit();
    for (a = 0x08; a <= 0x77; a++) {
        int r = probeAddr(a, &abrt, &data);
        if (r == 1) { found++; out("  0x%02X ACK (read 0x%02lX)\n", a, data); }
        else if (r < 0) { tmo++; out("  0x%02X timeout\n", a); }
        else if (!firstAbrt) firstAbrt = abrt;
    }
    iw(IC_ENABLE, 0);
    out("  %d device(s) answered, %d timeout(s); first TX_ABRT_SOURCE = 0x%lX (bit0 = 7-bit address NACK)\n",
        found, tmo, firstAbrt);
    out("  Expected with the camera sensors still unpowered: 0 devices, all NACK.\n");
}

/* ---- front camera (OmniVision OV2680 at 0x10): power-up, chip ID, power-down ----------------------
 * Pads (GPP_F, DW0 bit 0 = output level; the driver accepts writes only to these three pads, bit 0 only):
 *   F23 powerdown (low = powered down), F2 clock enable (high = on), F1 reset (low = in reset).
 * Sequence reviewed and approved 2026-11-18, see ArcaMiix-ACPI\FINDINGS.md. */
#define PAD_F1   1
#define PAD_F2   2
#define PAD_F23  23

static ULONG padLevel(int pad) { return mmr(CC_WIN_GPIOF, PAD_DW0(pad)) & 1; }

static int padSet(int pad, int level, const char *what)
{
    ULONG off = PAD_DW0(pad), v = mmr(CC_WIN_GPIOF, off);
    v = level ? (v | 1UL) : (v & ~1UL);
    if (mmw(CC_WIN_GPIOF, off, v)) return -1;
    out("  pad F%-2d %-22s -> %s   (DW0 now 0x%08lX)\n", pad, what, level ? "HIGH" : "low", mmr(CC_WIN_GPIOF, off));
    return (padLevel(pad) == (ULONG)level) ? 0 : -1;
}

/* read 'n' (1..2) bytes of the 16-bit register 'reg' of the sensor at 'addr'.  returns 0 = ok */
static int sensorRead(int addr, USHORT reg, int n, UCHAR *buf)
{
    int t, i;
    iw(IC_ENABLE, 0);
    if (waitDisabled()) return -1;
    iw(IC_TAR, (ULONG)addr);
    iw(IC_ENABLE, 1);
    (void)ir(IC_CLR_TXABRT);
    iw(IC_DATA_CMD, (ULONG)(reg >> 8));                /* write: register address, high byte */
    iw(IC_DATA_CMD, (ULONG)(reg & 0xFF));              /* write: register address, low byte */
    for (i = 0; i < n; i++)
        iw(IC_DATA_CMD, 0x100UL | (i == 0 ? 0x400UL : 0) | (i == n - 1 ? 0x200UL : 0));  /* read (+restart first, +stop last) */
    for (t = 0; t < 100; t++) {
        if (ir(IC_RAW_INTR) & 0x40) { out("  (abort, TX_ABRT_SOURCE 0x%lX)\n", ir(IC_TXABRT_SRC)); (void)ir(IC_CLR_TXABRT); return -2; }
        if (ir(IC_RXFLR) >= (ULONG)n) break;
        DosSleep(1);
    }
    if (t >= 100) return -3;
    for (i = 0; i < n; i++) buf[i] = (UCHAR)(ir(IC_DATA_CMD) & 0xFF);
    return 0;
}

static int chipId(int addr, UCHAR want0, UCHAR want1, const char *name)
{
    UCHAR b[2];
    int r = sensorRead(addr, 0x300A, 2, b);
    if (r) { out("  chip ID read at 0x%02X: no answer (code %d)\n", addr, r); return -1; }
    out("  chip ID registers 0x300A/0x300B = 0x%02X 0x%02X  => 0x%04X %s\n", b[0], b[1], (b[0] << 8) | b[1],
        (b[0] == want0 && b[1] == want1) ? name : "(does not match)");
    return (b[0] == want0 && b[1] == want1) ? 0 : -1;
}
static int chipIdFront(void) { return chipId(0x10, 0x26, 0x80, "= OV2680  OK"); }

/* ---- Phase 1: OV2680 start-up over I2C (no CSI-2 receiver yet) ------------------------------------
 * Register values are the facts of Linux drivers/media/i2c/ov2680.c (GPL-2.0): PLL multiplier 69 for the
 * 19.2 MHz clock, the global setting table, and the 800x600 binned mode computed as in ov2680_calc_mode().
 * The sensor then sends a colour-bar test pattern over MIPI; nothing receives it yet, so success here means:
 * every write accepted, readbacks match, stream-on stays set, the sensor still answers after 200 ms. */
static int g_stream;
static int g_rx;
static int g_cap;
static int g_img;                     /* real image: test pattern off, auto-exposure loop */
static int g_video;                   /* Phase 3: continuous capture through the ring of frame buffers */
static int g_q;                       /* quiet: suppress the per-capture set-up messages */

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
static const REGVAL ov2680_mode_800x600[] = {            /* binned: crop 1600x1200 at (8,8), output 800x600 */
    {0x370a, 0x23},
    {0x3800, 0x00}, {0x3801, 0x08}, {0x3802, 0x00}, {0x3803, 0x08},     /* h/v start = 8 */
    {0x3804, 0x06}, {0x3805, 0x47}, {0x3806, 0x04}, {0x3807, 0xb7},     /* h end 1607, v end 1207 */
    {0x3808, 0x03}, {0x3809, 0x20}, {0x380a, 0x02}, {0x380b, 0x58},     /* output 800 x 600 */
    {0x380c, 0x06}, {0x380d, 0xa8},                                      /* HTS 1704 */
    {0x380e, 0x05}, {0x380f, 0x0e},                                      /* VTS 1294 (30 fps) */
    {0x3810, 0x00}, {0x3811, 0x00}, {0x3812, 0x00}, {0x3813, 0x00},
    {0x3814, 0x31}, {0x3815, 0x31},                                      /* binning increments */
    {0x5704, 0x03}, {0x5705, 0x20}, {0x5706, 0x02}, {0x5707, 0x58},     /* ISP window 800 x 600 */
    {0x3820, 0xc2}, {0x3821, 0x01},
    {0x3500, 0x00}, {0x3501, 0x25}, {0x3502, 0x80}                       /* exposure 600 lines (<<4) */
};

static int sensorWrite(int addr, USHORT reg, const UCHAR *buf, int n)
{
    int t, i;
    iw(IC_ENABLE, 0);
    if (waitDisabled()) return -1;
    iw(IC_TAR, (ULONG)addr);
    iw(IC_ENABLE, 1);
    (void)ir(IC_CLR_TXABRT);
    iw(IC_DATA_CMD, (ULONG)(reg >> 8));
    iw(IC_DATA_CMD, (ULONG)(reg & 0xFF));
    for (i = 0; i < n; i++)
        iw(IC_DATA_CMD, (ULONG)buf[i] | (i == n - 1 ? 0x200UL : 0));
    for (t = 0; t < 100; t++) {
        if (ir(IC_RAW_INTR) & 0x40) { out("  (write abort at reg 0x%04X, TX_ABRT_SOURCE 0x%lX)\n", reg, ir(IC_TXABRT_SRC)); (void)ir(IC_CLR_TXABRT); return -2; }
        if ((ir(IC_STATUS) & 5) == 4) return 0;            /* TX FIFO empty, no activity */
        DosSleep(1);
    }
    return -3;
}

static int writeTable(const REGVAL *t, int n, const char *name)
{
    int i, r;
    for (i = 0; i < n; i++) {
        UCHAR v = t[i].val;
        r = sensorWrite(0x10, t[i].reg, &v, 1);
        if (r) { out("  !! %s: write 0x%04X <- 0x%02X failed (%d)\n", name, t[i].reg, v, r); return -1; }
    }
    out("  %-22s %2d registers written\n", name, n);
    return 0;
}

static int readByte(USHORT reg, UCHAR *v)
{
    UCHAR b[2];
    if (sensorRead(0x10, reg, 1, b)) return -1;
    *v = b[0];
    return 0;
}

static int expectReg(USHORT reg, UCHAR want, UCHAR mask)
{
    UCHAR v;
    if (readByte(reg, &v)) { out("  !! read 0x%04X failed\n", reg); return -1; }
    out("  0x%04X = 0x%02X (expect 0x%02X under mask 0x%02X) %s\n", reg, v, want, mask, ((v & mask) == (want & mask)) ? "ok" : "MISMATCH");
    return ((v & mask) == (want & mask)) ? 0 : -1;
}

static int capInit(int ring);
static void ov2680Video(void);
static void capArm(void);
static void capCollect(void);
static void ov2680Image(void);
static void cio2RxConfigure(void);
static void cio2RxEnable(void);
static void cio2RxObserve(const char *when);
static void cio2RxDisable(void);

static int ov2680Stream(void)
{
    UCHAR v, one = 1, zero = 0;
    int bad = 0;
    if (g_rx) cio2RxConfigure();
    if (g_cap && !g_img) {
        if (capInit(0)) return -1;
        capArm();
    }
    out("\n== OV2680: configure 800x600, %s, stream on ==\n", g_img ? "REAL IMAGE (test pattern off)" : "colour-bar test pattern");
    if (writeTable(ov2680_pll, 2, "PLL multiplier 69")) return -1;
    if (writeTable(ov2680_global, (int)(sizeof ov2680_global / sizeof ov2680_global[0]), "global settings")) return -1;
    if (writeTable(ov2680_mode_800x600, (int)(sizeof ov2680_mode_800x600 / sizeof ov2680_mode_800x600[0]), "mode 800x600 binned")) return -1;
    if (readByte(0x5080, &v)) return -1;
    if (g_img) v = (UCHAR)(v & ~0x80);                     /* test pattern OFF: real image */
    else       v = (UCHAR)((v & ~0x03) | 0x80);            /* colour bars (pattern 0) on */
    if (sensorWrite(0x10, 0x5080, &v, 1)) return -1;
    out("  test pattern ISP_CTRL00 (0x5080) <- 0x%02X (%s)\n", v, g_img ? "off" : "colour bars");
    if (g_rx && !g_img) { cio2RxObserve("before"); cio2RxEnable(); cio2RxObserve("rx on"); }
    if (sensorWrite(0x10, 0x0100, &one, 1)) return -1;
    if (g_img) {
        out("  stream on (0x0100 <- 1)\n");
        if (g_video) ov2680Video(); else ov2680Image();
    } else if (g_rx) {
        out("  stream on (0x0100 <- 1); observing the receiver for 200 ms\n");
        DosSleep(20);  cio2RxObserve("+20 ms");
        DosSleep(40);  cio2RxObserve("+60 ms");
        DosSleep(60);  cio2RxObserve("+120 ms");
        DosSleep(80);  cio2RxObserve("+200 ms");
    } else {
        out("  stream on (0x0100 <- 1); waiting 200 ms\n");
        DosSleep(200);
    }
    out("== read back ==\n");
    bad |= expectReg(0x0100, 0x01, 0x01);
    bad |= expectReg(0x3082, 0x45, 0xFF);
    bad |= expectReg(0x3809, 0x20, 0xFF);
    bad |= expectReg(0x380b, 0x58, 0xFF);
    bad |= expectReg(0x5080, g_img ? 0x00 : 0x80, 0x80);
    bad |= chipIdFront();
    sensorWrite(0x10, 0x0100, &zero, 1);
    out("  stream off (0x0100 <- 0)\n");
    bad |= expectReg(0x0100, 0x00, 0x01);
    out("\n  PHASE 1 RESULT: %s\n", bad ? "some checks FAILED" : "OV2680 configured, streamed (test pattern) and stopped cleanly");
    return bad ? -1 : 0;
}

static void frontCamera(void)
{
    int ok = 0, failed = 0;
    out("\n== front camera OV2680: power-up sequence ==\n");
    out("  before: F23 %lu  F2 %lu  F1 %lu  (all must be 0 = powered down, clock off, in reset)\n",
        padLevel(PAD_F23), padLevel(PAD_F2), padLevel(PAD_F1));
    if (padLevel(PAD_F23) || padLevel(PAD_F2) || padLevel(PAD_F1)) {
        out("  !! unexpected pad state - not touching the pads.\n");
        return;
    }
    i2cInit();
    if (padSet(PAD_F23, 1, "powerdown released")) failed = 1;
    DosSleep(10);
    if (!failed && padSet(PAD_F2, 1, "clock enable")) failed = 1;
    DosSleep(10);
    if (!failed) {
        ok = !chipIdFront();
        if (!ok) {
            out("  no valid chip ID: releasing reset (fallback)\n");
            if (padSet(PAD_F1, 1, "reset released")) failed = 1;
            DosSleep(10);
            if (!failed) ok = !chipIdFront();
        }
    }
    if (ok && g_stream) ov2680Stream();
    if (g_rx) { out("\n== CIO2 receiver off (always) ==\n"); cio2RxObserve("at stop"); cio2RxDisable(); }
    if (g_cap && !g_img) capCollect();
    out("\n== power-down (always) ==\n");
    padSet(PAD_F1, 0, "reset asserted");
    padSet(PAD_F2, 0, "clock disabled");
    padSet(PAD_F23, 0, "powered down");
    out("  after:  F23 %lu  F2 %lu  F1 %lu\n", padLevel(PAD_F23), padLevel(PAD_F2), padLevel(PAD_F1));
    out("\n  RESULT: %s\n", ok ? "FRONT CAMERA OV2680 ANSWERED WITH ITS CHIP ID" : (failed ? "pad write failed" : "no chip ID - sensor did not answer"));
}

/* ---- rear camera (OmniVision OV5648 at 0x36, focus actuator at 0x0C) ----------------------------
 * Pads: F14 power-enable (already high: rail on, never written), F3 clock enable (high = on), F0 reset and
 * F13 powerdown (both low = asserted).  Linux ov5648.c: both asserted, rails on, 5-10 ms, clock on, release
 * reset then powerdown, 20-25 ms, then registers; chip ID 0x300A/0x300B = 0x56 0x48. */
#define PAD_F0   0
#define PAD_F3   3
#define PAD_F13  13
#define PAD_F14  14

static void rearCamera(void)
{
    int ok = 0, failed = 0;
    out("\n== rear camera OV5648: power-up sequence ==\n");
    out("  before: F14 %lu (power-enable, must be 1)  F3 %lu  F0 %lu  F13 %lu  (must be 0)\n",
        padLevel(PAD_F14), padLevel(PAD_F3), padLevel(PAD_F0), padLevel(PAD_F13));
    if (!padLevel(PAD_F14) || padLevel(PAD_F3) || padLevel(PAD_F0) || padLevel(PAD_F13)) {
        out("  !! unexpected pad state - not touching the pads.\n");
        return;
    }
    i2cInit();
    DosSleep(10);
    if (padSet(PAD_F3, 1, "rear clock enable")) failed = 1;
    DosSleep(5);
    if (!failed && padSet(PAD_F0, 1, "rear reset released")) failed = 1;
    if (!failed && padSet(PAD_F13, 1, "rear powerdown released")) failed = 1;
    DosSleep(25);
    if (!failed) ok = !chipId(0x36, 0x56, 0x48, "= OV5648  OK");
    out("\n== power-down (always) ==\n");
    padSet(PAD_F13, 0, "rear powerdown asserted");
    padSet(PAD_F0, 0, "rear reset asserted");
    padSet(PAD_F3, 0, "rear clock disabled");
    out("  after:  F3 %lu  F0 %lu  F13 %lu  (F14 %lu untouched)\n", padLevel(PAD_F3), padLevel(PAD_F0), padLevel(PAD_F13), padLevel(PAD_F14));
    out("\n  RESULT: %s\n", ok ? "REAR CAMERA OV5648 ANSWERED WITH ITS CHIP ID" : (failed ? "pad write failed" : "no chip ID - sensor did not answer"));
}

static void restoreI2c(void)
{
    ULONG cmd = cfgRd(4) & 0xFFFF;
    iw(IC_ENABLE, 0);
    iw(LPSS_RESETS, 0);
    cfgWr(0x04, cmd & 0xFFF8);
    cfgWr(pmOff + 4, (cfgRd(pmOff + 4) & 0xFFFF7FFCUL) | 3);
    out("\n  I2C2 restored: PM control/status 0x%08lX, COMMAND 0x%04lX\n", cfgRd(pmOff + 4), cfgRd(4) & 0xFFFF);
}

/* ---- Phase 2 pre-checks, READ-ONLY: CIO2 PCI state/registers and VT-d (DMA remapping) status ---- */
static void cio2Reg(const char *name, ULONG off)
{
    out("    %-26s [0x%04lX] = 0x%08lX\n", name, off, mmr(CC_WIN_CIO2, (USHORT)off));
}

static void vtdUnit(int win, const char *name, ULONG base)
{
    ULONG ver = mmr((USHORT)win, 0x00), gsts = mmr((USHORT)win, 0x1C);
    out("  %s at 0x%08lX: VER 0x%08lX  CAP 0x%08lX%08lX  ECAP 0x%08lX%08lX\n", name, base, ver,
        mmr((USHORT)win, 0x0C), mmr((USHORT)win, 0x08), mmr((USHORT)win, 0x14), mmr((USHORT)win, 0x10));
    out("     GCMD 0x%08lX  GSTS 0x%08lX  RTADDR 0x%08lX%08lX  FSTS 0x%08lX\n", mmr((USHORT)win, 0x18), gsts,
        mmr((USHORT)win, 0x24), mmr((USHORT)win, 0x20), mmr((USHORT)win, 0x34));
    if (ver == 0xFFFFFFFFUL) { out("     => reads all ones: no register block here\n"); return; }
    out("     => DMA translation (TES, bit 31) is %s; root table pointer set (RTPS, bit 30) %s; interrupt remapping (IRES, bit 25) %s\n",
        (gsts & 0x80000000UL) ? "ENABLED" : "OFF", (gsts & 0x40000000UL) ? "yes" : "no", (gsts & 0x02000000UL) ? "on" : "off");
}

static void cio2Report(void)
{
    ULONG id, cmd, sts, cls, bar0, bar1, cap, hdr, v;
    int n, pm = 0, msi = 0;

    out("\n== CIO2 (PCI 00:14.3) config space ==\n");
    id = mmr(CC_WIN_CIO2CFG, 0x00);   cmd = mmr(CC_WIN_CIO2CFG, 0x04);
    cls = mmr(CC_WIN_CIO2CFG, 0x08);  bar0 = mmr(CC_WIN_CIO2CFG, 0x10);  bar1 = mmr(CC_WIN_CIO2CFG, 0x14);
    out("  id %04lX:%04lX  COMMAND 0x%04lX  STATUS 0x%04lX  class/rev 0x%08lX  BAR0 0x%08lX BAR1 0x%08lX\n",
        id & 0xFFFF, id >> 16, cmd & 0xFFFF, cmd >> 16, cls, bar0, bar1);
    out("  subsystem 0x%08lX  interrupt line/pin 0x%04lX\n", mmr(CC_WIN_CIO2CFG, 0x2C), mmr(CC_WIN_CIO2CFG, 0x3C) & 0xFFFF);
    if ((id & 0xFFFF) != 0x8086 || (id >> 16) != 0x9D32) { out("  !! not 8086:9D32 - stopping.\n"); return; }
    hdr = mmr(CC_WIN_CIO2CFG, 0x34);
    cap = hdr & 0xFF;
    for (n = 0; cap >= 0x40 && n < 16; n++) {
        v = mmr(CC_WIN_CIO2CFG, (USHORT)(cap & ~3UL));
        out("  capability id 0x%02lX at 0x%02lX\n", v & 0xFF, cap);
        if ((v & 0xFF) == 0x01) pm = (int)cap;
        if ((v & 0xFF) == 0x05) msi = (int)cap;
        cap = (v >> 8) & 0xFF;
    }
    if (pm) out("  PM control/status @0x%02X = 0x%08lX  => power state D%lu\n", pm + 4, mmr(CC_WIN_CIO2CFG, (USHORT)(pm + 4)), mmr(CC_WIN_CIO2CFG, (USHORT)(pm + 4)) & 3);
    if (msi) out("  MSI control @0x%02X = 0x%08lX  => MSI %s\n", msi, mmr(CC_WIN_CIO2CFG, (USHORT)msi), (mmr(CC_WIN_CIO2CFG, (USHORT)msi) & 0x10000UL) ? "enabled" : "disabled");
    out("  BAR0 base 0x%08lX: the driver's CIO2 window is at 0xB1710000 -> %s\n", bar0 & ~0xFUL,
        ((bar0 & ~0xFUL) == 0xB1710000UL) ? "MATCHES" : "!! DOES NOT MATCH - the register reads below are NOT from the CIO2");

    out("\n== CIO2 registers (read-only) ==\n");
    if (!(cmd & 2)) out("  (memory space is off: reads may return all ones)\n");
    cio2Reg("port0 CSIRX_ENABLE", 0x0000);        cio2Reg("port0 NOF_ENABLED_LANES", 0x0004);
    cio2Reg("port0 CSIRX_STATUS", 0x0018);        cio2Reg("port0 MIPIBE_ENABLE", 0x0100);
    cio2Reg("port1 CSIRX_ENABLE", 0x0400);        cio2Reg("port1 NOF_ENABLED_LANES", 0x0404);
    cio2Reg("port1 CSIRX_STATUS", 0x0418);        cio2Reg("port1 MIPIBE_ENABLE", 0x0500);
    cio2Reg("CGC", 0x1400);                       cio2Reg("D0I3C", 0x1408);
    cio2Reg("SENSOR_ACTIVE", 0x1410);             cio2Reg("INT_STS", 0x1414);
    cio2Reg("INT_EN", 0x1420);                    cio2Reg("PBM_ARB_CTRL", 0x1460);
    cio2Reg("DMA ch0 CDMABA", 0x1500);            cio2Reg("DMA ch0 CDMARI", 0x1504);
    cio2Reg("DMA ch0 CDMAC0", 0x1508);            cio2Reg("DMA ch0 CDMAC1", 0x150C);
    cio2Reg("port1 PXM_PXF_FMT_CFG0", 0x1730);    cio2Reg("port1 PXM_FRF_CFG", 0x1750);

    out("\n== VT-d (DMA remapping) status (read-only) ==\n");
    vtdUnit(CC_WIN_VTD1, "DRHD #1 (all PCI devices except the GPU: includes CIO2)", 0xFED91000UL);
    vtdUnit(CC_WIN_VTD0, "DRHD #0 (GPU 00:02.0 only)", 0xFED90000UL);
}

/* ---- Phase 2 step 1: leave and re-enter the CIO2 low-power state (D0I3C), nothing else is written ---- */
static void cio2KeyRegs(const char *when)
{
    out("  registers %s:\n", when);
    cio2Reg("D0I3C", 0x1408);              cio2Reg("CGC", 0x1400);
    cio2Reg("SENSOR_ACTIVE", 0x1410);      cio2Reg("INT_STS", 0x1414);
    cio2Reg("PBM_ARB_CTRL", 0x1460);       cio2Reg("DMA ch0 CDMAC0", 0x1508);
    cio2Reg("port1 CSIRX_ENABLE", 0x0400); cio2Reg("port1 CSIRX_STATUS", 0x0418);
    cio2Reg("port1 PXM_FRF_CFG", 0x1750);
}

static void cio2Wake(int keep)
{
    ULONG v;
    int t;
    out("\n== CIO2 wake test: D0I3C (0x1408) <- 0x8 (leave D0i3), then %s ==\n", keep ? "leave it awake" : "put it back (0x4)");
    cio2KeyRegs("before");
    if (mmw(CC_WIN_CIO2, 0x1408, 0x8)) { out("  !! the driver refused the write\n"); return; }
    for (t = 0; t < 100; t++) {
        v = mmr(CC_WIN_CIO2, 0x1408);
        if (!(v & 4)) break;
        DosSleep(1);
    }
    out("  D0I3C after the write: 0x%08lX  (I3 bit %s after %d ms)\n", v, (v & 4) ? "STILL SET" : "cleared", t);
    cio2KeyRegs("awake");
    if (!keep) {
        mmw(CC_WIN_CIO2, 0x1408, 0x4);
        DosSleep(10);
        out("  D0I3C after the restore write: 0x%08lX\n", mmr(CC_WIN_CIO2, 0x1408));
    }
}

/* ---- Phase 2 step 2: port 1 (front camera, 1 lane) CSI-2 receiver set-up with DMA OFF, then observe ------
 * Follows Linux cio2_hw_init() (ipu3-cio2.c) minus: DMA channel set-up, master interrupt enable (INT_EN 0x1420,
 * the CIO2 shares IRQ 16 and nothing handles it), clock gating, LTR.  PCI INTx is also masked while the receiver runs.
 * D-PHY timing for the OV2680 link of 331.2 MHz (PHASE0-CIO2-REGMAP.md section 5): clock settle 1327, data settle 1312. */
#define P1 0x400UL

static void cw(ULONG off, ULONG v) { mmw(CC_WIN_CIO2, (USHORT)off, v); }
static ULONG cr(ULONG off) { return mmr(CC_WIN_CIO2, (USHORT)off); }

static void cio2RxConfigure(void)
{
    int i;
    out("\n== CIO2 port 1: receiver set-up (DMA stays off, no interrupts) ==\n");
    mmw(CC_WIN_CIO2CFG, 0x04, 0x0406);                 /* mask PCI INTx first */
    out("  PCI COMMAND now 0x%04lX (INTx disabled)\n", mmr(CC_WIN_CIO2CFG, 0x04) & 0xFFFF);
    cw(0x1408, 0x8);                                   /* leave D0i3 */
    out("  D0I3C -> 0x%08lX\n", cr(0x1408));
    cw(P1 + 0x24, 0);    cw(P1 + 0x28, 1327);          /* clock lane: termen, settle */
    cw(P1 + 0x2C, 0);    cw(P1 + 0x30, 1312);          /* data lane 0: termen, settle */
    cw(0x1464, 4UL | (16UL << 8) | (21UL << 16));      /* PBM watermarks (Linux values) */
    cw(0x1468, 40UL | (22UL << 8) | (2UL << 16) | (1UL << 24) | (1UL << 29));
    cw(P1 + 0x1C, 0xFF);  cw(P1 + 0x20, 0xFFFFFF);     /* clear HS / LP lane status */
    cw(0x1008, 0x2);      cw(0x100C, 0xC);             /* FB_HPLL_FREQ, ISCLK_RATIO */
    for (i = 0; i < 4; i++)  cw(P1 + 0x174 + 4UL * i, 1);       /* short packet LUT */
    for (i = 0; i < 16; i++) cw(P1 + 0x184 + 4UL * i, 1);       /* long packet LUT: disregard */
    cw(P1 + 0x168, 1);                                 /* global LUT disregard */
    cw(0x17E8, 0xFFFFFFFFUL);                          /* EXT_IE enable (status only, INT_EN master stays 0) */
    cw(P1 + 0x304, 0x3FFFF); cw(P1 + 0x310, 0x3FFFF);  /* port IRQ mask / enable */
    cw(P1 + 0x300, 0);       cw(P1 + 0x314, 0);        /* edge / level-not-pulse */
    cw(0x1424, 0x8F0FFFFFUL);                          /* EXT_OE enable */
    cw(0x1730, (1UL << 2));                            /* 10 bits per pixel, 64-byte packing */
    cw(P1 + 0x184, (0UL << 1) | (0UL << 5) | (0x2BUL << 7));   /* LUT entry 0: sid 0, vc 0, RAW10 (0x2B) */
    cw(P1 + 0x108, 0);   cw(P1 + 0x120, 0);            /* comp format vc 0, force raw8 off */
    cw(0x1754, 0);                                     /* SID2BID */
    cw(P1 + 0x004, 1);                                 /* one data lane */
    cw(0x1750, (16UL << 3) | (1UL << 8) | (1UL << 9) | (1UL << 10));   /* frame receive: CRC threshold, mask ECC bits */
    cw(P1 + 0x30C, 0x3FFFF);                           /* clear port IRQs */
    cw(0x1418, 0xFFFFFFFFUL); cw(0x17E4, 0xFFFFFFFFUL); cw(0x1414, 0xFFFFFFFFUL);   /* clear global status */
    out("  readback: lanes %lu, clk settle %lu, data settle %lu, FMT_CFG0 0x%lX, FRF_CFG 0x%lX, LUT0 0x%lX\n",
        cr(P1 + 4), cr(P1 + 0x28), cr(P1 + 0x30), cr(0x1730), cr(0x1750), cr(P1 + 0x184));
}

static void cio2RxEnable(void)
{
    cw(P1 + 0x100, 1);                                 /* MIPI backend first */
    cw(P1 + 0x000, 1);                                 /* then the CSI-2 receiver */
    out("  receiver enabled: CSIRX_ENABLE %lu, MIPIBE_ENABLE %lu\n", cr(P1), cr(P1 + 0x100));
}

/* ---- Phase 2 step 3: DMA capture of ONE frame into the driver's capture area ---- */
static UCHAR g_blk[4096];

static int capIo(USHORT fn, ULONG val, USHORT off, void *data, ULONG dlen, ULONG *outval, USHORT *outoff)
{
    CC_REQ q; ULONG lp = sizeof q, ld = dlen, rc;
    q.win = 0; q.off = off; q.val = val;
    rc = DosDevIOCtl(hMM, CC_CATEGORY, fn, &q, sizeof q, &lp, data, dlen, &ld);
    if (outval) *outval = q.val;
    if (outoff) *outoff = q.off;
    return (int)rc;
}

static int capRead(ULONG off, USHORT len, UCHAR *buf)
{
    return capIo(CC_FN_CAPREAD, off, len, buf, len, NULL, NULL);
}

static ULONG g_capPfn;

static int capInit(int ring)
{
    ULONG phys = 0; USHORT pages = 0, rc;
    if (!g_q) out("\n== capture area ==\n");
    rc = (USHORT)capIo(CC_FN_CAPINFO, 0, 0, NULL, 0, &phys, &pages);
    if (rc || !phys) { out("  !! the driver has no capture area (rc %u, phys 0x%lX)\n", rc, phys); return -1; }
    g_nbuf = (pages >= 5) ? (int)((pages - 5) / 151) : 0;
    if (g_nbuf < 1 || CAP_PAGESOF(g_nbuf) != pages) { out("  !! unexpected capture area size: %u pages\n", pages); return -1; }
    if (ring && g_nbuf < 2) { out("  !! ring mode needs at least 2 frame buffers (the driver has %d)\n", g_nbuf); return -1; }
    if (!g_q) out("  capture area: physical 0x%08lX, %u pages (%lu bytes), %d frame buffer(s)\n", phys, pages, (ULONG)pages * 4096UL, g_nbuf);
    rc = (USHORT)capIo(CC_FN_CAPINIT, ring ? 1UL : 0UL, 0, NULL, 0, &g_capPfn, NULL);
    if (rc) { out("  !! CAPINIT failed rc=%u\n", rc); return -1; }
    if (!g_q) out("  DMA tables built (%s); FBPT page frame 0x%lX; frame buffers filled with 0xA5, guard pages with 0xDEADBEEF\n",
                  ring ? "ring: slot i -> buffer i % nb" : "slot 0 only", g_capPfn);
    return 0;
}

static void capArm(void)
{
    if (!g_q) out("  arming DMA channel 0 (INT_EN per-channel bits only, no master interrupt)\n");
    cw(0x1420, 0x00001001UL);                          /* IOC ch0 (bit 0) + IOS ch0 (bit 12); bit 24 stays 0 */
    cw(0x1474, 0);                                     /* PBM_FOPN_ABORT cleared */
    cw(0x1500, g_capPfn);                              /* CDMABA: the FBPT page frame */
    cw(0x1508, CAP_CDMAC0);                            /* CDMAC0: 32 slots, width 2, FS/FE interrupts, DMA enable */
    cw(0x150C, 0x10000UL);                             /* CDMAC1 */
    cw(P1 + 0x30C, 0x3FFFF); cw(0x1418, 0xFFFFFFFFUL); cw(0x17E4, 0xFFFFFFFFUL); cw(0x1414, 0xFFFFFFFFUL);
    if (!g_q) out("  CDMABA 0x%lX  CDMAC0 0x%08lX  CDMAC1 0x%lX  INT_EN 0x%lX\n", cr(0x1500), cr(0x1508), cr(0x150C), cr(0x1420));
}

static void capCollect(void)
{
    ULONG o, i, ctrl, nbytes, pat = 0, nonpat = 0, dummyNz = 0, guardBad = 0;
    UCHAR hdr[32];
    static const UCHAR gpat[4] = { 0xEF, 0xBE, 0xAD, 0xDE };
    FILE *f;
    int firstNonPat = -1;

    out("\n== captured data ==\n");
    if (capRead(0, 32, hdr)) { out("  !! cannot read the FBPT\n"); return; }
    ctrl = *(ULONG *)&hdr[0];
    nbytes = *(ULONG *)&hdr[20];
    out("  FBPT slot 0: ctrl 0x%08lX (VALID bit %s) cur_line %u frame_num %u | entry 2: timestamp 0x%08lX num_of_bytes %lu last_page_bytes %u pages %u\n",
        ctrl, (ctrl & 1) ? "STILL SET" : "cleared = frame finished", *(USHORT *)&hdr[4], *(USHORT *)&hdr[6],
        *(ULONG *)&hdr[16], nbytes, *(USHORT *)&hdr[24], *(USHORT *)&hdr[26]);
    out("  expected num_of_bytes for a full frame: 614400\n");

    f = fopen("frame.raw", "wb");
    for (o = CAP_FRAME; o < CAP_FRAME + CAP_FRAME_BYTES; o += 4096) {
        if (capRead(o, 4096, g_blk)) { out("  !! read failed at 0x%lX\n", o); break; }
        if (f) fwrite(g_blk, 1, 4096, f);
        for (i = 0; i < 4096; i++) {
            if (g_blk[i] == 0xA5) pat++;
            else { nonpat++; if (firstNonPat < 0) firstNonPat = (int)(o - CAP_FRAME + i); }
        }
    }
    if (f) fclose(f);
    out("  frame area: %lu bytes still 0xA5 (untouched), %lu bytes written by the DMA; first changed byte at offset %d\n",
        pat, nonpat, firstNonPat);
    out("  saved frame.raw (614400 bytes)\n");

    for (o = 0; o < 3; o++) {
        if (!capRead(CAP_FRAME + o * 1024UL, 16, g_blk))
            out("  line %lu first 16 bytes: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X\n", o,
                g_blk[0], g_blk[1], g_blk[2], g_blk[3], g_blk[4], g_blk[5], g_blk[6], g_blk[7],
                g_blk[8], g_blk[9], g_blk[10], g_blk[11], g_blk[12], g_blk[13], g_blk[14], g_blk[15]);
    }
    if (!capRead(CAP_DUMMYPG, 4096, g_blk))
        for (i = 0; i < 4096; i++) if (g_blk[i]) dummyNz++;
    out("  dummy page: %lu non-zero bytes (frames after the first land here)\n", dummyNz);
    for (o = CAP_GUARD; o < CAP_BYTES; o += 4096) {
        if (capRead(o, 4096, g_blk)) continue;
        for (i = 0; i < 4096; i++) if (g_blk[i] != gpat[i & 3]) guardBad++;
    }
    out("  guard pages: %lu bytes changed (must be 0)  %s\n", guardBad, guardBad ? "!! DMA WROTE PAST THE FRAME" : "ok");
}

/* ---- real image: auto-exposure loop around the one-frame DMA capture ---- */
static void cio2RxStopDma(void)
{
    int t;
    cw(P1 + 0x000, 0);
    cw(P1 + 0x100, 0);
    cw(0x1508, 0);
    for (t = 0; t < 500; t++) { if (cr(0x1508) & 0x80000000UL) break; DosSleep(1); }
    if (!(cr(0x1508) & 0x80000000UL)) out("  !! DMA NOT HALTED (CDMAC0 0x%08lX)\n", cr(0x1508));
    cw(0x1750, cr(0x1750) | 4UL);
    cw(0x1474, 0x100UL);
    DosSleep(5);
    cw(0x1474, 0);
    cw(0x1750, (16UL << 3) | (1UL << 8) | (1UL << 9) | (1UL << 10));
    cw(0x1420, 0);
}

static int sensorSetExposure(ULONG lines)          /* registers 0x3500-0x3502 hold lines << 4 */
{
    UCHAR b[3];
    ULONG v = lines << 4;
    b[0] = (UCHAR)((v >> 16) & 0xFF); b[1] = (UCHAR)((v >> 8) & 0xFF); b[2] = (UCHAR)(v & 0xFF);
    return sensorWrite(0x10, 0x3500, b, 3);
}

static int sensorSetGain(ULONG g)                  /* registers 0x350A/0x350B, range 0..1023 */
{
    UCHAR b[2];
    b[0] = (UCHAR)((g >> 8) & 0xFF); b[1] = (UCHAR)(g & 0xFF);
    return sensorWrite(0x10, 0x350A, b, 2);
}

/* sample every 20th line of the captured frame: mean raw value (0..1023), saturated and dark counts */
static void frameStats(ULONG *mean, ULONG *sat, ULONG *dark)
{
    ULONG y, x, n = 0, sum = 0;
    *sat = 0; *dark = 0; *mean = 0;
    for (y = 0; y < 600; y += 20) {
        if (capRead(CAP_FRAME + y * 1024UL, 1024, g_blk)) return;
        for (x = 0; x < 800; x++) {
            ULONG bit = (x % 25) * 10UL, base = (x / 25) * 32UL, idx = base + (bit >> 3);
            ULONG w = (ULONG)g_blk[idx] | ((ULONG)g_blk[idx + 1] << 8) | ((ULONG)g_blk[idx + 2] << 16);
            ULONG p = (w >> (bit & 7)) & 0x3FF;
            sum += p; n++;
            if (p >= 1020) (*sat)++;
            if (p <= 4) (*dark)++;
        }
    }
    if (n) *mean = sum / n;
}

static void saveFrame(const char *name)
{
    ULONG o;
    FILE *f = fopen(name, "wb");
    if (!f) return;
    for (o = CAP_FRAME; o < CAP_FRAME + CAP_FRAME_BYTES; o += 4096) {
        if (capRead(o, 4096, g_blk)) break;
        fwrite(g_blk, 1, 4096, f);
    }
    fclose(f);
}

static void ov2680Image(void)
{
    ULONG exp = 800, gain = 250, mean = 0, sat = 0, dark = 0, bytes;
    int it;
    UCHAR h[32];
    char fn[32];
    const ULONG target = 380, vts_max = 1286;

    out("\n== real image: capture + auto-exposure (target mean %lu of 1023) ==\n", target);
    g_q = 1;
    for (it = 1; it <= 7; it++) {
        UCHAR sv0 = 0, sv1 = 1;
        sensorWrite(0x10, 0x0100, &sv0, 1);             /* stream off: the receiver must be enabled BEFORE the sensor starts */
        DosSleep(30);
        sensorSetExposure(exp);
        sensorSetGain(gain);
        if (capInit(0)) break;
        capArm();
        cio2RxEnable();
        sensorWrite(0x10, 0x0100, &sv1, 1);             /* stream on: the first frame goes into slot 0 */
        DosSleep(150);
        cio2RxStopDma();
        h[20] = h[21] = h[22] = h[23] = 0;
        capRead(0, 32, h);
        bytes = *(ULONG *)&h[20];
        frameStats(&mean, &sat, &dark);
        sprintf(fn, "img_%d.raw", it);
        saveFrame(fn);
        out("  #%d exposure %4lu lines gain %4lu : slot0 ctrl %lX line %u bytes %lu | mean %4lu  saturated %lu  dark %lu  -> %s\n",
            it, exp, gain, *(ULONG *)&h[0], *(USHORT *)&h[4], bytes, mean, sat, dark, fn);
        if (bytes != 614400UL) { out("  (incomplete frame, repeating)\n"); continue; }
        if (mean >= 300 && mean <= 460 && sat < 400) { out("  exposure good\n"); break; }
        if (mean < 12) mean = 12;
        exp = exp * target / mean;
        if (exp > vts_max) { gain = gain * exp / vts_max; exp = vts_max; }
        if (exp < 8) { gain = gain * exp / 8; if (gain < 16) gain = 16; exp = 8; }
        if (gain > 1023) gain = 1023;
        if (gain < 16) gain = 16;
    }
    g_q = 0;
}

/* ---- Phase 3: continuous capture through the ring of frame buffers ----
 * The driver builds 32 FBPT slots; slot i writes frame buffer i % nb.  The hardware walks the slots in order and
 * clears VALID in each slot it finishes.  This program polls the next slot, copies the finished frame out (the
 * way a viewer would), checks that the hardware did not start overwriting that buffer during the copy (the slot
 * nb places ahead shares it), and gives the slot back (CC_FN_CAPARM).  A slot that is not re-armed in time makes
 * the DMA halt; that is detected (no frame for 1.5 s) and the pipeline is restarted. */
static UCHAR g_frame[614400UL];
static ULONG g_vSecs = 20, g_vExp = 1286, g_vGain = 1023;

static ULONG nowMs(void)
{
    ULONG t = 0;
    DosQuerySysInfo(QSV_MS_COUNT, QSV_MS_COUNT, &t, sizeof t);
    return t;
}

static int frameCopy(ULONG base)
{
    ULONG o;
    for (o = 0; o < 614400UL; o += 0x8000UL) {
        USHORT n = (USHORT)((614400UL - o > 0x8000UL) ? 0x8000UL : (614400UL - o));
        if (capRead(base + o, n, g_frame + o)) return -1;
    }
    return 0;
}

/* mean raw value (0..1023) over every 20th line of a copied frame */
static ULONG memMean(void)
{
    ULONG y, x, n = 0, sum = 0;
    for (y = 0; y < 600; y += 20) {
        const UCHAR *row = g_frame + y * 1024UL;
        for (x = 0; x < 800; x++) {
            ULONG bit = (x % 25) * 10UL, idx = (x / 25) * 32UL + (bit >> 3);
            ULONG w = (ULONG)row[idx] | ((ULONG)row[idx + 1] << 8) | ((ULONG)row[idx + 2] << 16);
            sum += (w >> (bit & 7)) & 0x3FF;
            n++;
        }
    }
    return n ? sum / n : 0;
}

static void saveBuf(const char *name)
{
    FILE *f = fopen(name, "wb");
    if (!f) return;
    fwrite(g_frame, 1, 614400UL, f);
    fclose(f);
}

static int videoStart(void)
{
    UCHAR sv0 = 0, sv1 = 1;
    sensorWrite(0x10, 0x0100, &sv0, 1);                 /* stream off: the receiver must be enabled BEFORE the sensor starts */
    DosSleep(30);
    sensorSetExposure(g_vExp);
    sensorSetGain(g_vGain);
    if (capInit(1)) return -1;
    capArm();
    cio2RxEnable();
    sensorWrite(0x10, 0x0100, &sv1, 1);
    return 0;
}

static void videoStop(void)
{
    UCHAR sv0 = 0;
    sensorWrite(0x10, 0x0100, &sv0, 1);
    cio2RxStopDma();
}

static void ov2680Video(void)
{
    ULONG t0, tNow, tSec, tLast, t1, t2, tRun;
    ULONG frames = 0, good = 0, torn = 0, bad = 0, secFrames = 0, secGood = 0, copySum = 0, copyMax = 0;
    ULONG slot = 0, ctrl, bytes, fn, prevFn = 0, fnGaps = 0, mean = 0, rp, dist, restarts = 0, sec = 0;
    UCHAR h[32];
    int haveFn = 0, saved1 = 0, saved2 = 0;

    g_q = 1;
    out("\n== continuous capture: %lu s, exposure %lu lines, gain %lu ==\n", g_vSecs, g_vExp, g_vGain);
    if (videoStart()) { g_q = 0; return; }
    out("  %d frame buffers, 32 slots; polling every slot in order\n", g_nbuf);
    t0 = tSec = tLast = nowMs();
    for (;;) {
        tNow = nowMs();
        if (tNow - t0 >= g_vSecs * 1000UL) break;
        if (tNow - tSec >= 1000UL) {
            sec++;
            out("  t=%2lus  frames %3lu  good %3lu | total %4lu good %4lu torn %lu bad %lu | mean %4lu | copy avg %lu ms max %lu ms | frame_num gaps %lu\n",
                sec, secFrames, secGood, frames, good, torn, bad, mean, frames ? copySum / frames : 0UL, copyMax, fnGaps);
            secFrames = secGood = 0;
            tSec += 1000UL;
        }
        if (capRead(slot << 7, 32, h)) { out("  !! cannot read slot %lu\n", slot); break; }
        ctrl = *(ULONG *)&h[0];
        if (ctrl & 1UL) {                               /* the hardware has not finished this slot */
            if (tNow - tLast > 1500UL) {
                out("  !! no frame for 1.5 s: slot %lu ctrl %08lX | CDMAC0 %08lX CDMARI %08lX | OE %08lX INT_STS %08lX\n",
                    slot, ctrl, cr(0x1508), cr(0x1504), cr(0x1418), cr(0x1414));
                if (++restarts > 3) { out("  !! too many restarts, giving up\n"); break; }
                out("  restarting the pipeline (restart %lu)\n", restarts);
                videoStop();
                slot = 0; haveFn = 0;
                if (videoStart()) break;
                tLast = nowMs();
            } else DosSleep(2);
            continue;
        }
        t1 = nowMs();
        bytes = *(ULONG *)&h[20];
        fn = *(USHORT *)&h[6];
        if (haveFn && ((fn - prevFn) & 0xFFFFUL) != 1UL) fnGaps++;
        prevFn = fn; haveFn = 1;
        {
            int copied = !frameCopy(CAP_FRAME + (slot & (ULONG)(g_nbuf - 1)) * CAP_FRAME_BYTES);
            rp = cr(0x1504) & 0xFFUL;                   /* the slot the hardware is working on now */
            dist = (rp - slot) & 31UL;
            if (!copied || bytes != 614400UL) bad++;
            else if (dist >= (ULONG)g_nbuf) torn++;     /* it reached the slot that shares this buffer during the copy */
            else {
                good++; secGood++;
                mean = memMean();
                tRun = nowMs() - t0;
                if (!saved1) { saveBuf("vid_first.raw"); saved1 = 1; }
                else if (!saved2 && tRun > g_vSecs * 500UL) { saveBuf("vid_mid.raw"); saved2 = 1; }
            }
        }
        t2 = nowMs();
        copySum += t2 - t1;
        if (t2 - t1 > copyMax) copyMax = t2 - t1;
        frames++; secFrames++;
        capIo(CC_FN_CAPARM, slot, 0, NULL, 0, NULL, NULL);
        slot = (slot + 1) & 31UL;
        tLast = t2;
    }
    tNow = nowMs() - t0;
    videoStop();
    out("\n  SUMMARY: %lu s | frames %lu (good %lu, torn %lu, bad %lu) | %lu.%02lu frames/s | frame_num gaps %lu | restarts %lu | avg copy %lu ms\n",
        tNow / 1000UL, frames, good, torn, bad, tNow ? good * 1000UL / tNow : 0UL, tNow ? (good * 100000UL / tNow) % 100UL : 0UL,
        fnGaps, restarts, frames ? copySum / frames : 0UL);
    out("  last frames saved as vid_first.raw / vid_mid.raw (614400 bytes each, same format as img_N.raw)\n");
    g_q = 0;
}

static void cio2RxObserve(const char *when)
{
    out("  [%-10s] CSIRX_STATUS %08lX HS %08lX LP %08lX | port IRQ %08lX | BE %08lX BEirq %08lX stall %08lX | INT_STS %08lX IE %08lX OE %08lX act %08lX\n",
        when, cr(P1 + 0x18), cr(P1 + 0x1C), cr(P1 + 0x20), cr(P1 + 0x308), cr(P1 + 0x104), cr(P1 + 0x124), cr(P1 + 0x16C),
        cr(0x1414), cr(0x17E4), cr(0x1418), cr(0x1410));
    if (g_cap) {
        UCHAR h[32];
        out("               DMA: CDMARI %08lX CDMAC0 %08lX", cr(0x1504), cr(0x1508));
        if (!capRead(0, 32, h))
            out(" | slot0 ctrl %08lX line %u frame %u bytes %lu\n", *(ULONG *)&h[0], *(USHORT *)&h[4], *(USHORT *)&h[6], *(ULONG *)&h[20]);
        else out("\n");
    }
}

static void cio2RxDisable(void)
{
    cw(P1 + 0x000, 0);
    cw(P1 + 0x100, 0);
    if (g_cap) {                                       /* halt DMA channel 0 and wait for HALTED (Linux: up to 2 s) */
        int t;
        cw(0x1508, 0);
        for (t = 0; t < 2000; t++) { if (cr(0x1508) & 0x80000000UL) break; DosSleep(1); }
        out("  DMA channel 0 %s after %d ms (CDMAC0 0x%08lX)\n", (cr(0x1508) & 0x80000000UL) ? "HALTED" : "NOT HALTED", t, cr(0x1508));
        cw(0x1750, cr(0x1750) | 4UL);                  /* FRF_CFG abort */
        cw(0x1474, 0x100UL);                           /* abort port 1 frame open */
        DosSleep(5);
        cw(0x1474, 0);
        cw(0x1750, (16UL << 3) | (1UL << 8) | (1UL << 9) | (1UL << 10));
        cw(0x1420, 0);                                 /* no per-channel enables left */
    }
    cw(P1 + 0x304, 0);  cw(P1 + 0x310, 0);
    cw(P1 + 0x30C, 0x3FFFF); cw(0x1418, 0xFFFFFFFFUL); cw(0x17E4, 0xFFFFFFFFUL); cw(0x1414, 0xFFFFFFFFUL);
    cw(0x1408, 0x4);
    mmw(CC_WIN_CIO2CFG, 0x04, 0x0006);
    out("  receiver off: CSIRX_ENABLE %lu, MIPIBE_ENABLE %lu, D0I3C 0x%lX, PCI COMMAND 0x%04lX\n", cr(P1), cr(P1 + 0x100), cr(0x1408), mmr(CC_WIN_CIO2CFG, 0x04) & 0xFFFF);
}

int main(int argc, char **argv)
{
    int up = 0, down = 0, front = 0, rear = 0, cio2 = 0, wake = 0, keep = 0;
    ULONG action, rc, bar0, v, cmd, pmc;
    char err[64] = "";

    if (argc > 1 && !strcmp(argv[1], "up")) up = 1;
    else if (argc > 1 && !strcmp(argv[1], "down")) down = 1;
    else if (argc > 1 && !strcmp(argv[1], "front")) { front = 1; up = 1; }
    else if (argc > 1 && !strcmp(argv[1], "rear")) { rear = 1; up = 1; }
    else if (argc > 1 && !strcmp(argv[1], "stream")) { front = 1; up = 1; g_stream = 1; }
    else if (argc > 1 && !strcmp(argv[1], "rx")) { front = 1; up = 1; g_stream = 1; g_rx = 1; }
    else if (argc > 1 && !strcmp(argv[1], "capture")) { front = 1; up = 1; g_stream = 1; g_rx = 1; g_cap = 1; }
    else if (argc > 1 && !strcmp(argv[1], "image")) { front = 1; up = 1; g_stream = 1; g_rx = 1; g_cap = 1; g_img = 1; }
    else if (argc > 1 && !strcmp(argv[1], "video")) {
        front = 1; up = 1; g_stream = 1; g_rx = 1; g_cap = 1; g_img = 1; g_video = 1;
        if (argc > 2) g_vSecs = (ULONG)atol(argv[2]);
        if (argc > 3) g_vExp = (ULONG)atol(argv[3]);
        if (argc > 4) g_vGain = (ULONG)atol(argv[4]);
        if (g_vSecs < 1) g_vSecs = 1;
        if (g_vSecs > 3600) g_vSecs = 3600;
    }
    else if (argc > 1 && !strcmp(argv[1], "cio2")) cio2 = 1;
    else if (argc > 1 && !strcmp(argv[1], "cio2wake")) { wake = 1; keep = (argc > 2 && !strcmp(argv[2], "keep")); }
    else if (argc > 1) { printf("usage: i2cprobe [up|down|front|rear|stream|rx|capture|image|video [secs [exposure gain]]|cio2|cio2wake [keep]]   (no argument = read-only)\n"); return 1; }

    logf = fopen("i2cprobe.log", "w");
    out("i2cprobe - Miix 510 I2C2 / camera GPIO probe  (%s)\n", front ? "FRONT: powers I2C2 and the front camera, reads its chip ID, restores both" :
        up ? "UP: powers I2C2" : down ? "DOWN: restores I2C2" : "READ-ONLY");
    out("==================================================\n");

    rc = DosOpen("OEMHLP$", &hOem, &action, 0, 0, OPEN_ACTION_OPEN_IF_EXISTS,
                 OPEN_ACCESS_READONLY | OPEN_SHARE_DENYNONE | OPEN_FLAGS_FAIL_ON_ERROR, NULL);
    if (rc) { out("DosOpen(OEMHLP$) rc=%lu\n", rc); return 1; }
    rc = DosOpen("I2CCAM$", &hMM, &action, 0, 0, OPEN_ACTION_OPEN_IF_EXISTS,
                 OPEN_ACCESS_READWRITE | OPEN_SHARE_DENYNONE | OPEN_FLAGS_FAIL_ON_ERROR, NULL);
    if (rc) { out("DosOpen(I2CCAM$) rc=%lu - is DEVICE=C:\\I2CCAM.SYS loaded?\n", rc); return 1; }
    {
        CC_REQ q; ULONG lp = sizeof q, ld = 0;
        q.win = 0; q.off = 0; q.val = 0;
        rc = DosDevIOCtl(hMM, CC_CATEGORY, CC_FN_INFO, &q, sizeof q, &lp, NULL, 0, &ld);
        if (rc || q.val != CC_MAGIC) { out("I2CCAM$ info call failed rc=%lu val=0x%lX\n", rc, q.val); return 1; }
        out("I2CCAM$ driver version 0x%04X, %u windows\n", q.off, q.win);
      { ULONG cp = 0; USHORT cpg = 0;
        if (!capIo(CC_FN_CAPINFO, 0, 0, NULL, 0, &cp, &cpg)) out("I2CCAM$ capture area: physical 0x%08lX, %u pages\n", cp, cpg); }
    }

    if (cio2) { cio2Report(); out("\nDone.\n"); return 0; }
    if (wake) { cio2Wake(keep); out("\nDone.\n"); return 0; }

    out("\n== PCI 00:15.2 ==\n");
    if (pciRead(0x00, &v) || (v & 0xFFFF) != 0x8086 || (v >> 16) != 0x9D62) {
        out("00:15.2 is not 8086:9D62 (read 0x%08lX) - stopping.\n", v); return 1;
    }
    showCfg();
    if (!pmOff) return 1;
    pciRead(0x10, &bar0);
    if ((bar0 & 0xF) != 4) { out("BAR0 is not 64-bit memory - stopping.\n"); return 1; }
    bar0 &= ~0xFUL;
    out("  I2C2 BAR0 = 0x%08lX\n", bar0);

    out("\n== GPP_F camera pads (read-only) ==\n");
    showPads();

    pciRead(0x04, &cmd);
    pciRead((UCHAR)(pmOff + 4), &pmc);
    if (up) {
        out("\n== powering I2C2 ==\n");
        cfgWr(pmOff + 4, (cfgRd(pmOff + 4) & 0xFFFF7FFCUL));          /* D0, same as _PS0 */
        DosSleep(10);
        cfgWr(0x04, (cmd & 0xFFFF) | 0x0006);                           /* memory + bus master; status bits written as 0 (W1C) */
        out("  PM control/status now 0x%08lX, COMMAND 0x%04lX\n", cfgRd(pmOff + 4), cfgRd(4) & 0xFFFF);
    } else if (down) {
        out("\n== restoring I2C2 ==\n");
        if ((pmc & 3) == 0 && (cmd & 2)) {
            iw(IC_ENABLE, 0); iw(LPSS_RESETS, 0);
        }
        cfgWr(0x04, (cmd & 0xFFF8));                                    /* clear I/O/mem/busmaster */
        cfgWr(pmOff + 4, (cfgRd(pmOff + 4) & 0xFFFF7FFCUL) | 3);      /* D3hot */
        out("  PM control/status now 0x%08lX, COMMAND 0x%04lX\n", cfgRd(pmOff + 4), cfgRd(4) & 0xFFFF);
        out("\nDone.\n");
        return 0;
    }

    pciRead(0x04, &cmd);
    pciRead((UCHAR)(pmOff + 4), &pmc);
    out("\n== I2C2 controller registers ==\n");
    if ((pmc & 3) != 0 || !(cmd & 2)) {
        out("  I2C2 is powered down (D%lu, memory space %s) - registers not read. Run 'i2cprobe up' to power it.\n",
            pmc & 3, (cmd & 2) ? "on" : "off");
        out("\nDone.\n");
        return 0;
    }
    if (bar0 != 0xB1745000UL) { out("BAR0 0x%08lX is not the window the driver maps (0xB1745000) - stopping.\n", bar0); return 1; }
    showI2c();
    if (up) {
        if (!(ir(LPSS_RESETS) & 3)) {
            out("  releasing LPSS reset (RESETS <- 3)\n");
            iw(LPSS_RESETS, 3);
            DosSleep(10);
        }
        showI2c();
        if (ir(IC_COMP_TYPE) != 0x44570140UL) {
            out("\n!! IC_COMP_TYPE is not 0x44570140 - the controller is not answering as a DesignWare I2C.\n"
                "   Not scanning.  Run 'i2cprobe down' to restore.\n");
        } else {
            out("\n  DesignWare I2C controller found and answering.\n");
            if (front) frontCamera();
            else if (rear) rearCamera();
            else doScan();
        }
        if (front || rear) restoreI2c();
    }
    out("\nDone.\n");
    return 0;
}
