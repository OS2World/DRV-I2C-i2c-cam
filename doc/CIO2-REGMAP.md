# Phase 0 result: CIO2 register map and what Phase 2 must program

Written 2026-11-18. Source material (public Linux GPL-2.0 files, saved in `linux-refs/` for reading only; NOT to be copied into the driver repository):
`ipu3-cio2.c`, `ipu3-cio2.h` (CIO2 receiver driver), `ipu-bridge.c` (how the ACPI SSDB becomes port/lane/VCM info), `ov2680.c`, `ov5648.c` (sensor drivers).
Everything below is a reading of those sources plus the ACPI facts from FINDINGS.md. Nothing was run. Items marked **(verify)** need a check on the real hardware.

## 1. Facts that match this tablet (good news)

* The Linux driver binds to **PCI 8086:9D32** (`CIO2_PCI_ID 0x9d32`) and uses **BAR0** as its register window. The wiki hardware report lists exactly this device at **00:14.3**, 64-bit **BAR0 = 0xB1710000**, Command 0x0006 (memory + bus master already on), power state D0, MSI disabled, IRQ 16 shared. **Use the PCI BAR0 (0xB1710000, read it from config space again before mapping), not the 0xFE400000 that the ACPI CIO2 device (INT343E) lists**: that ACPI resource belongs to the ACPI-side camera description and is not what the PCI driver maps. (The report is from another boot; the BAR is assigned by firmware and normally the same, but verify.)
* SSDB mapping (ipu-bridge.c): **SSDB `link` = CSI-2 port number, `lanes` = number of data lanes**. From our decode: rear OV5648 = **port 0, 2 lanes**; front OV2680 = **port 1, 1 lane**. Both are valid for the "4-4-2-2 lanes" split programmed by Linux (`PBM_ARB_CTRL`).
* The SSDB `vcmtype` of the rear camera is 6, which Linux's table maps to **dw9806b** (Dongwoon DW9806B); consistent with the chip answering at I2C **0x0C** in our scan. So the rear autofocus motor is a DW9806B.
* Sensor MCLK in the SSDB is 19.2 MHz for both cameras (matches what the clock-enable pin provides).
* Raw output formats are 10-bit Bayer, which CIO2 accepts. OV2680 reports its Bayer order by flip setting (default SBGGR10); OV5648 SBGGR10.

## 2. The data path (what Linux does)

```
sensor --MIPI CSI-2--> CIO2 port N (CSI-RX + MIPI backend) --> pixel format/packing --> DMA channel 0 --> frame buffer pointer table (FBPT) --> LOP pages --> RAM
```

Frame format written to memory: **10-bit raw Bayer, packed: 32 bytes for every 25 pixels (last 6 LSBs unused); every line is padded to a multiple of 64 bytes: bytes per line = ceil(width/50) * 64.**
Examples: 800x600 -> 1024 B/line, 614,400 B per frame (150 pages); 1600x1200 -> 2048 B/line, 2,457,600 B (600 pages); 2592x1944 -> 3328 B/line, 6,469,632 B (about 1580 pages).

## 3. Register map (offsets from BAR0; per-port block = BAR0 + 0x400 * port)

Per-port (base = 0x400 * port):

| Offset | Name | Meaning |
|---|---|---|
| +0x000 | CSIRX_ENABLE | 1 = receiver on (written last, after the MIPI backend) |
| +0x004 | CSIRX_NOF_ENABLED_LANES | number of data lanes |
| +0x018 / +0x01C / +0x020 | CSIRX_STATUS / _DLANE_HS / _DLANE_LP | status; Linux writes mask 0xFF to HS and 0xFFFFFF to LP to clear |
| +0x02C + 8*lane, +0x030 + 8*lane | DLY_CNT_TERMEN / SETTLE (lane 0..3; the clock lane is index -1, i.e. +0x24 / +0x28) | HS terminate-enable and settle timing in 0.0625 ns units |
| +0x100 | MIPIBE_ENABLE | MIPI backend on (written before CSIRX_ENABLE) |
| +0x108 + 4*vc | MIPIBE_COMP_FORMAT | 0 |
| +0x120 | MIPIBE_FORCE_RAW8 | 0 |
| +0x168 | MIPIBE_GLOBAL_LUT_DISREGARD | 1 |
| +0x174 + 4*vc | MIPIBE_SP_LUT_ENTRY | 1 (vc 0..3) |
| +0x184 + 4*m | MIPIBE_LP_LUT_ENTRY (m 0..15) | 1 = disregard; entry 0 = (SID<<1)|(vc<<5)|(format 0x2B<<7) for RAW10 |
| +0x300..+0x314 | IRQCTRL EDGE/MASK/STATUS/CLEAR/ENABLE/LEVEL_NOT_PULSE | 18-bit port IRQ block; Linux sets MASK=ENABLE=0x3FFFF, EDGE=0, LEVEL_NOT_PULSE=0 |

Global (BAR0 + offset; shared by all ports):

| Offset | Name | Linux value / meaning |
|---|---|---|
| 0x1008 / 0x100C | FB_HPLL_FREQ / ISCLK_RATIO | 0x2 / 0xC |
| 0x1400 | CGC (clock gating) | PRIM_TGE+SIDE_TGE+XOSC_TGE+D3I3_TGE+CSI2_INTERFRAME_TGE+CSI2_PORT_DCGE+SIDE_DCGE+PRIM_DCGE+ROSC_DCGE+XOSC_DCGE, holdoff 3 (<<20) and 5 (<<24) |
| 0x1408 | D0I3C | runtime PM: write bit 2 (I3) to suspend, bit 3 (RR) to resume |
| 0x140C | SWRESET | bit 0 |
| 0x1414 / 0x1420 | INT_STS / INT_EN | EN = bit 24 (IRQ) + IOC(ch 0) + IOS(ch 0) |
| 0x1418 / 0x1424 | INT_STS_EXT_OE / INT_EN_EXT_OE | EN = 0x8F0FFFFF |
| 0x17E4 / 0x17E8 | INT_STS_EXT_IE / INT_EN_EXT_IE | EN = 0xFFFFFFFF |
| 0x1460 | PBM_ARB_CTRL | lanes div 0 (4-4-2-2), LE_EN (bit 7), PLL_POST_SHTDN 2<<8, PLL_AHD_WK_UP 480<<16 |
| 0x1464 / 0x1468 | PBM_WMCTRL1 / 2 | WMCTRL1 = 4 / 16<<8 / 21<<16; WMCTRL2 = 40 / 22<<8 / 2<<16 / 1<<24 / OBFF_MEM_EN |
| 0x1474 | PBM_FOPN_ABORT | 0 at start; per-port abort bits at stop |
| 0x1480 / 0x1484 / 0x1488 | LTRCTRL / LTRVAL23 / LTRVAL01 | LTRDYNEN; values 175/90/90/90, scale 2 (latency tolerance; probably not needed on OS/2 **(verify)**) |
| 0x1500 + 0x10*n | CDMABA(n) | FBPT base **page frame number** (bus address >> 12) for DMA channel n |
| 0x1504 + 0x10*n | CDMARI(n) | read pointer: current FBPT entry (low 8 bits) |
| 0x1508 + 0x10*n | CDMAC0(n) | FBPT length-1 (bits 7:0), FBPT width (bits 15:8) = 2, INTR_ON_FE (27), INTR_ON_FS (26), FIFO_FULL update (28), DMA_EN (30), DMA_HALTED (31) |
| 0x150C + 0x10*n | CDMAC1(n) | 1 << 16 (line-number update) |
| 0x1700 + 0x30*port | PXM_PXF_FMT_CFG0 | BPP_10 (1<<2) \| PCK_64B (0) in the SID0 field |
| 0x1720 + 0x30*port | PXM_FRF_CFG | CRC threshold 16<<3, mask ECC bits 8/9/10; ABORT = bit 2 |
| 0x1724 + 0x30*port | PXM_SID2BID0 | 0 |

Linux uses DMA channel 0 and only one stream at a time (`cur_queue`), whichever port it is.

## 4. The start-up sequence Linux performs (cio2_hw_init, in order)

1. Compute D-PHY timing from the sensor link frequency (formula in section 5) and write TERMEN/SETTLE for the clock lane and every data lane in use.
2. Program PBM watermarks (WMCTRL1/2) and PBM_ARB_CTRL.
3. Clear CSIRX_STATUS_DLANE_HS and _LP; write FB_HPLL_FREQ and ISCLK_RATIO.
4. MIPI backend: SP_LUT_ENTRY(0..3)=1; LP_LUT_ENTRY(0..15)=1; GLOBAL_LUT_DISREGARD=1.
5. Interrupt enables (EXT_IE, port IRQCTRL, EXT_OE, INT_EN).
6. Pixel format register: 10 bits per pixel, 64-byte packing; LP_LUT_ENTRY(0) = format 0x2B (RAW10); COMP_FORMAT, FORCE_RAW8 = 0; SID2BID0 = 0.
7. NOF_ENABLED_LANES = lanes; CGC; LTR registers.
8. Zero CDMABA/CDMAC0/CDMAC1 for all 20 DMA channels.
9. Enable DMA channel 0: CDMABA = FBPT page frame; CDMAC0 = (32-1) length, width 2, INTR_ON_FE, INTR_ON_FS, FIFO_FULL update, DMA_EN, DMA_HALTED; CDMAC1 = 1<<16.
10. PBM_FOPN_ABORT = 0; PXM_FRF_CFG.
11. Clear all interrupt status registers.
12. **MIPIBE_ENABLE = 1, then CSIRX_ENABLE = 1** (receiver last). Then the SENSOR is told to start streaming (stream-on register).
Stop: IRQ mask/enable = 0, CSIRX_ENABLE = 0, MIPIBE_ENABLE = 0, CDMAC0 = 0 and wait for the HALTED bit (poll, up to 2 s), set ABORT bits per port.
Power: the driver itself only writes D0I3C (bit 3 on resume, bit 2 on suspend); the PCI device is enabled with memory + bus master, MSI, DMA mask 39 bits.

## 5. D-PHY timing formula and worked values

register = (A/1e9 + B * UI) / 0.0625e-9, UI = 1 / (2 * link_freq). Linux uses the minimum A,B: clock settle A=95 B=-8; data settle A=85 B=-2; TERMEN A=0 B=0 (so 0 for clock and data).
Integer form in the driver: `r = 16*B*(500000000>>8) / (freq>>8) + 16*A`.

| Sensor | link freq | clock settle | data settle | termen |
|---|---|---|---|---|
| OV2680 (19.2 MHz xvclk, PLL x69) | 331.2 MHz = 19.2e6/2/2*69 | 1327 | 1312 | 0 |
| OV5648 (Linux default, 24 MHz xvclk) | 210 MHz (10-bit mode) | 1216 | 1284 | 0 |
(computed here by hand from the formula; **verify** by running the arithmetic in code).

## 6. The FBPT (frame buffer pointer table) and buffers

* One **FBPT** = 32 buffers x 8 entries x 16 bytes = 4096 bytes (one page), physically contiguous, 4 KB aligned; CDMABA gets its page frame number. Entry layout (16 bytes, packed): first entry: ctrl(u32) [VALID=bit0, IOC=bit1, IOS=bit2, SUCCXFAIL=bit3, completion code from bit 4], cur_line_num(u16), frame_num(u16), first_page_offset(u32); second entry: timestamp(u32), num_of_bytes(u32), last_page_available_bytes(u16), num_of_pages(u16); each of the 8 entries per buffer ends with lop_page_addr(u32) = page frame number of one **LOP**.
* A **LOP** (list of pointers) = one 4 KB page of 1024 32-bit page frame numbers of the buffer's 4 KB pages. One buffer may use up to 8 LOPs = 8192 pages = 32 MB. Buffer pages may be scattered in RAM, only each 4 KB page must be physically addressable by the device.
* **Dummy page + dummy LOP**: one page and one LOP whose 1024 entries all point at the dummy page; unused FBPT entries point at it so the DMA engine never runs off the end ("safety net"). Entry after the last real LOP of a buffer also points at the dummy LOP.
* Queue a buffer: fill the entries, `num_of_pages`, `last_page_available_bytes`, then set ctrl = VALID|IOC|IOS **last** (write barrier). The engine halts if it reaches an entry without VALID, so keep it fed. On frame completion (IOC interrupt) the driver reads `num_of_bytes` of the second entry, hands the buffer on and re-initialises the entry to the dummy frame.
* Addresses are page frame numbers (physical address >> 12) in 32-bit fields here, so buffers below 16 TB are fine; the device DMA mask is 39 bits. On this machine everything we allocate will be below 4 GB anyway.

## 7. Interrupts and status
Handler: read INT_STS (0x1414), loop: write it back, process: OE (output error, from INT_STS_EXT_OE), IOC per channel (frame done), IOS (frame start), IOIE/IOIRQ (CSI-2 receiver errors: per-port status from EXT_IE and the port IRQCTRL status register). The error list in the source names the 18 port IRQ bits (header ECC, CRC, FIFO overflow, frame/line sync, D-PHY SoT/sync errors ...). **For bring-up, polling these registers and the FBPT first-entry ctrl/CDMARI is enough; no interrupt is required.** The PCI IRQ is shared (IRQ 16 with eight others) and Linux uses MSI.

## 8. Sensor-side facts

**OV2680 (front, 1 lane, 19.2 MHz xvclk):** I2C 0x10, chip ID 0x300A = 0x2680. Streaming: write PLL multiplier 0x3081 = 69 (link 331.2 MHz, pixel rate 662.4 Mpix/s... as Linux: pixel_rate = link_freq*2), then the **global setting table (about 30 registers, e.g. 0x3016=0x1C, 0x3503=0x03, 0x3603=0x39, ... 0x5792=0x00)**, then the mode registers (crop 0x3800-0x3807, output size 0x3808-0x380B, HTS 0x380C = 1704, VTS 0x380E set by vblank, 0x3810-0x3815, 0x3820/0x3821 = flips/binning 0xC0/0x00 or binned 0xC2/0x01, 0x5704/0x5706 window), controls (exposure 0x3500, gain 0x350A), then **0x0100 = 1**. Output SBGGR10 1x10, 1 lane, frame size 1600x1200 or 800x600 (binned), 30 fps at 66 MHz pixel clock. Test pattern: ISP_CTRL00 (0x5080) bit 7 enable, bits 1:0 pattern (color bars, random, square, black). Exposure max VTS-8.
**OV5648 (rear, 2 lanes):** I2C 0x36, chip ID 0x300A/0x300B = 0x56 0x48; **Linux assumes XVCLK = 24 MHz and its PLL tables (pre_div 3, mul 105 for 10-bit => link 210 MHz) do not apply to our 19.2 MHz clock**: new PLL values must be derived (the datasheet or the Linux register comments are the only guide) - a Phase 1 task and a risk. Modes: 2592x1944 (15 fps), 1920x1080-class, 1280x960 and smaller crops (hts/vts in the table), 8- or 10-bit, MIPI lanes set via 0x3018, MIPI timing registers 0x4800-0x4838, ISP/AWB registers 0x5000-, test patterns in a menu (random, color bars, rolling bars, squares). Rear focus motor: DW9806B at I2C 0x0C.

## 9. What Phase 1 and Phase 2 must therefore do

Phase 1 (sensor, I2C only, front OV2680 first because its Linux tables apply directly at 19.2 MHz):
1. Add a sensor-write path to i2cprobe/the driver: 16-bit register writes (sensorRead already exists).
2. Write the OV2680 global setting table, PLL multiplier 69, a small mode (800x600 binned), test pattern = color bars, then 0x0100 = 1. Check it stays alive (registers read back, no I2C error). No data can be seen yet.

Phase 2 (CIO2, new driver code, 16-bit PDD):
1. Find CIO2's real BAR0 from PCI config, map it (new GDT window; same method as MIIXMEM$), keep an allow-list of register offsets.
2. Allocate: one FBPT page, one dummy page, one dummy LOP page, one LOP page per buffer, and the frame buffer pages (DevHelp memory; physical addresses needed for each 4 KB page - **verify that AllocPhys / VMAlloc + VirtToPhys / PageListToLin give us what we need**). Start with ONE small buffer (150 pages for 800x600) and read it back.
3. Program section 4 for port 1, 1 lane, using the section 5 timing values; sensor stream-on after the receiver is enabled; poll FBPT ctrl / CDMARI / INT_STS and the CSIRX status, then check the bytes in the buffer against the test pattern (color bars have a known layout).
4. Always: on any error, set the abort bits, CDMAC0 = 0, disable the receiver and stop the sensor; never leave DMA running into freed memory.

## 10. Open questions after Phase 0 (answered only by trying)
1. Does PCI 00:14.3 still show BAR0 0xB1710000 in D0 with memory enabled? (read-only: needs a PCI config read of 00:14.3, a small addition to the test tool).
2. Is VT-d translation actually ON for device 00:14.3? The DMAR table (decoded below) puts 00:14.3 behind the second DMA-remapping unit (see section 12); whether translation is enabled is a register read (GSTS bit 31 at 0xFED91000+0x1C) that needs a new read-only window in MIIXMEM$.
3. Is the LTR / OBFF setup needed or can it be skipped on this machine?
4. Which D-PHY lanes are wired to which port on this board (the Linux driver trusts the SSDB: port 1 for the front camera with 1 lane).
5. OV5648 PLL values for 19.2 MHz (needed only for the rear camera).
6. Are the 10-bit packed frames exactly as the Linux format description says (check against the color-bar test pattern).

## 11. Licence note
All register numbers above are facts read from public Linux sources (GPL-2.0). Our driver stays GPL-2.0-only; any code taken from Linux must keep the notice, and PROVENANCE.md must list what was taken. Writing our own code from these facts (as done for the RTL drivers) is the preferred route.

## 12. DMAR (VT-d) decoded from the saved ACPI table (read 2026-11-18)

* Host address width 39 bits; flags: interrupt remapping supported, x2APIC opt-out.
* **DRHD #0, register base 0xFED90000**: scope = PCI 00:02.0 only (the GPU).
* **DRHD #1, register base 0xFED91000, INCLUDE_PCI_ALL**: every other PCI device, so **00:14.3 (CIO2) and 00:05.0 (Imaging Unit) sit behind this unit**; also the IOAPIC, HPET and the four Serial IO I2C controllers (ACPI scopes).
* **RMRR** (regions the firmware requires to stay DMA-reachable): 0x8CB7A000-0x8CB99FFF for 00:14.0 (xHCI USB) and 0x8D800000-0x8FFFFFFF for 00:02.0 (GPU stolen memory).
* Interpretation: the firmware describes the units, but a typical BIOS leaves DMA translation **disabled** at OS hand-off, and OS/2 never programs VT-d, so DMA from CIO2 would use plain physical addresses like every other device on the tablet (the xHCI and NVMe DMA already works that way on ArcaOS). This is an assumption to **verify** (GSTS TES bit); if translation were on, CIO2 DMA to our buffers would be blocked and show up as an output-error interrupt/status.

## 13. Read-only checks on the real tablet (2026-11-18, driver MIIXMEM$ 0x0103, `i2cprobe cio2`)
Answers to open questions 1 and 2:
* **CIO2 is 8086:9D32 at 00:14.3, BAR0 = 0xB1710000 (matches the window), COMMAND 0x0006 (memory + bus master on), PM state D0, MSI capability present (at 0x90) but disabled, interrupt line 0x10 = IRQ 16 (shared).** Registers respond (not all ones).
* All ports idle: CSIRX_ENABLE, MIPIBE_ENABLE, NOF_ENABLED_LANES = 0 on ports 0 and 1; INT_STS = INT_EN = 0; DMA channel 0 CDMABA/CDMARI/CDMAC1 = 0 and **CDMAC0 = 0x80000000 (DMA_HALTED set = idle)**.
* **PBM_ARB_CTRL already reads 0x01E00280, exactly the value Linux programs** (LE_EN, PLL_POST_SHTDN 2, PLL_AHD_WK_UP 480): the firmware/hardware default matches Linux. CGC = 0x05303D7E, PXM_FRF_CFG(port 1) = 0x00000784 (not Linux's value; will be overwritten).
* **D0I3C (0x1408) = 0x0000000C: the I3 bit (bit 2) is set** = the block is in its low-power D0i3 state; Linux's "runtime resume" writes the RR bit (bit 3, value 8) to leave it. First action in Phase 2: write D0I3C = 0x8 and check that bit 2 clears **(verify)**.
* **VT-d: both DMA-remapping units have GSTS = 0 and GCMD = 0: translation is OFF, no root table.** So CIO2 DMA uses plain physical addresses and nothing blocks it. This resolves the IOMMU risk of the plan.
* Remapping hardware found: version 1.0, CAP 0x00D2008C40660462 (unit #1), ECAP 0xF050DA.

## 14. Phase 2 step 1 result (2026-11-18, driver 0x0104, `i2cprobe cio2wake`)
The only CIO2 write the driver allows is D0I3C (0x1408) with value 8 (leave D0i3) or 4 (enter D0i3).
* First boot state 0x0000000C (I3 and RR set); after the first cycle the resting value is 0x00000004 (I3 only).
* Write 8: D0I3C -> 0x00000000 immediately (0 ms). Nothing else changed (CGC, SENSOR_ACTIVE, INT_STS, PBM_ARB_CTRL, CDMAC0 = 0x80000000, port 1 CSIRX_ENABLE/STATUS, PXM_FRF_CFG all identical before and after).
* Write 4: D0I3C -> 0x00000004 (back in low power). Repeated twice with the same result, so the wake/sleep step is reliable and reversible.
Note on tooling: my ssh output filter `grep -v store` also removed every line containing "restore"; use `grep -v -E "quantum|store now|openssh.com"`.

## 15. Phase 2 step 2 result (2026-11-18, driver 0x0105, `i2cprobe rx`): THE RECEIVER SEES THE SENSOR
Set-up of port 1 (1 lane, RAW10, clock settle 1327, data settle 1312, Linux register values without DMA, without the master interrupt enable 0x1420, PCI INTx masked via COMMAND 0x0406). All 30-odd register writes read back as written. Receiver enabled first (MIPIBE, then CSIRX), then the OV2680 streamed its colour bars:
* Before stream-on: everything 0 except SENSOR_ACTIVE (0x1410) = 0x02000000 (port 1 flag) once the receiver is enabled.
* **After stream-on: INT_STS = 0x00800000 (IOOE, output error) and INT_STS_EXT_OE = 0x02000000 (output error on CSI-2 bus 1)** - in Linux's words (ipu3-cio2.c `cio2_irq_handle_once`): "SRAM is full and FS received". With DMA off this is exactly what a working data path produces: a frame start arrived and the pixel data had nowhere to go. CSIRX_STATUS toggled to 1 and MIPIBE status showed 1 at +120 ms, SENSOR_ACTIVE bit 4 toggled (line/frame activity). These changes appear only after the sensor starts streaming.
* Everything then shut down in order: receiver off, D0I3C back to 4, PCI COMMAND back to 0x0006, sensor stream off, pads low, I2C2 in D3.
* Not seen: CSIRX_DLANE_HS/LP status bits (they read 0: either cleared by our own clear or not latched; not needed).
* No interrupt storm, no hang: INTx masked and INT_EN never enabled.
Conclusion: the D-PHY timing, lane count, port number and pixel path are right enough for the receiver to detect the sensor's frames. Next: DMA buffers (Phase 2 step 3).

## 16. Phase 2 step 3 result (2026-11-18, driver 0x0106, `i2cprobe capture`): ONE FRAME CAPTURED BY DMA
* Driver MIIXMEM$ 0x0106 allocates a 156-page contiguous block with DevHelp AllocPhys at boot (ArcaMiix: physical 0x00DFB000, page aligned), builds the FBPT (32 slots x 8 entries), dummy page, dummy list of pointers and the 150-page frame list inside it, and accepts only DMA register values computed from that block. CLOSE stops the DMA if a program dies.
* DMA channel 0 programmed exactly as Linux (CDMABA = 0xDFB, CDMAC0 = 0xDC00021F written, reads back 0x4C00021F while running, CDMAC1 = 0x10000, INT_EN = 0x1001 with the master bit 24 clear, PCI INTx masked).
* After the OV2680 started its colour bars: **INT_STS = 0x1001 (frame start + frame end for channel 0), slot 0 ctrl 0x07 -> 0x06 (VALID cleared by the hardware), cur_line 600, frame_num 1, num_of_bytes 614400, last_page_available_bytes 4095, num_of_pages 150**; the DMA read pointer advanced 1, 3, 5, 8, 15 (later frames went into the dummy page: 2624 non-zero bytes).
* Frame area: **all 614,400 bytes written (0 left at the 0xA5 fill), guard pages untouched (0 bytes changed)**, DMA halted immediately on request (CDMAC0 -> 0x80000000), receiver, D0I3C, PCI COMMAND and I2C2 all restored.
* Decoding (decode_ipu3.py in this folder): packed RAW10, 25 pixels per 32 bytes little-endian, line stride 1024 bytes for 800 pixels, Bayer order BGGR. Result: **a perfect 8-bar colour-bar test pattern (white, yellow, cyan, green, magenta, red, blue, black)** - frame-front-colourbars-800x600.raw, frame_front_BGGR.png.
This proves the whole hardware path: sensor -> MIPI CSI-2 (1 lane) -> CIO2 -> DMA -> RAM -> decode, on ArcaOS, without Intel firmware.

## 17. Real image captured (2026-11-18, `i2cprobe image`, driver 0x0106)
* Test pattern off (0x5080 bit 7 = 0), OV2680 800x600 binned, exposure/gain set per frame (0x3500-02 = lines<<4, 0x350A/0B gain 0..1023).
* **Important sequencing rule:** the CIO2 receiver (and DMA) must be enabled BEFORE the sensor starts streaming. Enabling it while the sensor already streams captures nothing (slot 0 stays untouched: ctrl 7, 0 bytes) - the receiver needs the sensor's start-of-transmission at stream-on. Each capture therefore does: stream off -> set exposure/gain -> init DMA tables -> arm DMA -> enable receiver -> stream on -> wait 150 ms -> stop receiver/DMA.
* Result: every iteration delivered a complete frame (ctrl 6 = valid cleared, 600 lines, 614400 bytes). The scene was very dark (room lights low): even at maximum exposure (1286 lines) and gain (1023) the mean raw value was about 21 of 1023 (black level about 16), so the auto-exposure loop could not reach its target of 380.
* Contrast-stretched decode (img_2_stretched.png): **a real scene** - a dark room with a chair/furniture silhouette against a lit area, greenish because no white balance is applied yet, noisy because of the maximum gain. First real picture from the tablet camera on ArcaOS.
* To improve: more light (or a longer frame time: raising VTS 0x380E/F beyond 1294 lines lowers fps and allows longer exposure), software white balance and gamma, noise reduction; black level about 16 should be subtracted.

## 18. Software image pipeline (2026-11-18, isp.py in this folder)
Python/numpy prototype of the pipeline that Phase 4 will port to C for ArcaOS: unpack packed RAW10 -> optional temporal average of several frames -> black level (16 counts) -> bilinear (3x3 normalised) demosaic, BGGR -> gray-world white balance (clamped 0.5-4x) -> digital gain to a mean luminance target -> soft highlight roll-off -> sRGB gamma -> denoise (3x3 median + light blur on luma, strong blur on chroma, chroma pulled to neutral in the shadows).
Result on the dark scene (6 averaged frames, exposure 1286 lines, gain 1023): front_avg6.png; comparison with the raw stretched frame: front_before_after.png. The chair, the bright window and a framed picture on the wall are clearly recognisable; the remaining grain and greenish shadows come from the very low light. A lit scene or a longer exposure (higher VTS) will improve it far more than further processing.
