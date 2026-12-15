# Picture capture on the Lenovo Miix 510-12ISK (ArcaMiix): what the project involves

Written 2026-11-18, after both camera sensors were powered and identified over I2C (FINDINGS.md). Nothing here has been built yet.
Items marked **(verify)** come from memory of the Linux drivers or general MIPI knowledge and have not been checked against a source in this project.

## 1. Where we are and what is still missing

Done: I2C2 controller up, front OV2680 (0x10) and rear OV5648 (0x36) powered and answering with their chip IDs, pin recipe and polarities known, a safe memory-window driver (MIIXMEM$) and a test tool.

A picture needs three more layers, none of which exists on ArcaOS:

```
sensor (OV2680 / OV5648)  --MIPI CSI-2 lanes-->  CIO2 receiver (PCI 8086:9D32, regs at 0xFE400000)  --DMA-->  RAM (raw Bayer frames)
                                                                                                              |
                                          software "image pipeline" in a program: unpack, demosaic, white balance, gamma, JPEG
                                                                                                              |
                                                                       viewer (Webcam Monitor Video, or our own window)
```

* **Sensor streaming**: write the sensor's start-up register table over I2C (resolution, frame rate, MIPI clock, lanes), then set stream-on.
* **CIO2 driver**: configure the CSI-2 receiver and its D-PHY, set up DMA buffers, handle frame-start/end.
* **Picture processing**: the camera delivers raw Bayer data, not a picture.

## 2. What we do NOT need

* **Intel's ImgU image-processing firmware.** The Skylake "Imaging Unit" (8086:1919) is the hardware ISP and it needs an Intel firmware blob. The CIO2 receiver alone, however, captures raw frames into memory without it **(verify against the Linux ipu3-cio2 driver, which captures raw frames without loading ImgU firmware)**. We would do the image processing in software on the CPU, so the proprietary blob and its licence are avoided.
* A UVC webcam stack: these are not USB devices (lsusb shows none).

## 3. The work, in phases (each ends with a go/no-go)

**Phase 0 - read the references (no hardware).**
Read Linux `drivers/media/pci/intel/ipu3/ipu3-cio2.c` (+ header), the OV2680 and OV5648 sensor drivers (register tables, MIPI link frequency, lane counts), and Intel's public notes. Decide the licence route: Linux code is GPL-2.0 and so is this project, so reuse is possible with attribution, but PROVENANCE.md must say exactly what came from where.
Output: register map of the CIO2 pieces we need and the sensor start-up tables. Cost: low.

**Phase 1 - make a sensor produce frames, checked over I2C only.**
Load a start-up table, stream on. Without CSI we cannot see data, but the sensors' **test pattern** registers and the frame counters/status help prove the sensor runs. Front OV2680 first: 1 lane, small raw modes (for example 800x600 RAW10).
Gate: sensor starts and holds streaming without a fault.

**Phase 2 - CIO2 bring-up: capture ONE frame (the hard gate).**
Power CIO2 (PCI 9D32 at 00:14.3, it already has Memory+BusMaster in the wiki report), configure the CSI-2 port and the D-PHY (lane count, HS-settle timing from the sensor link frequency **(verify)**), build the frame-buffer pointer tables, start DMA, enable the sensor's test pattern, and read the captured bytes back.
New in the driver: DMA-capable buffers (physical addresses below 4 GB, page list), MMIO windows for CIO2 (0xFE400000, 64 KB) and probably the sideband/PMC bits.
Gate: a known test pattern arrives intact in memory. If not, this is where the project can stall: the D-PHY and CIO2 details are only documented by the Linux code.

**Phase 3 - continuous capture.**
A ring of buffers, frame-complete handling, restart on error. Interrupt line is shared (PCI IRQ 16 is shared by about nine devices in the wiki report), so either handle a shared IRQ properly or poll from a timer.
Gate: tens of minutes of stable streaming without a hang. This must not disturb the other drivers (Wi-Fi USB, NVMe, audio).

**Phase 4 - user-mode picture pipeline and delivery.**
A program reads raw frames (through a character device or IOCtl), unpacks the Intel packed 10-bit format **(verify: CIO2 packs 10-bit pixels, 25 pixels per 32 bytes)**, demosaics, applies white balance, simple auto-exposure/gain through sensor registers, gamma, and JPEG encodes.
Delivery idea that reuses what Wim Brul's page describes: serve **MJPEG over HTTP (port 14225) and/or the named pipe \PIPE\Webcam\Video** exactly like his Webcam Server, so his Webcam Monitor Video (`wmvideo /h`) shows the Miix camera without changes. This ties the project back to the original goal.
Cost: moderate; mostly ordinary C code (demosaic, JPEG).

**Phase 5 - polish.**
Front/rear selection, a few resolutions and frame rates, rear autofocus motor (address 0x0C, the actuator type must be identified first), power-down when idle, install package, README, licence, release notes.

## 4. Decisions and constraints

* **Driver technology.** The existing MIIXMEM$ is 16-bit (64 KB data limit, DevHelp services). Capture needs big buffers: a frame is about 0.6 MB (800x600 RAW10), 2.4 MB (1600x1200) or 12 MB (full 5 MP rear). The 16-bit DevHelp memory services (VMAlloc, AllocPhys, PageListToLin) can hold these outside the data segment **(verify sizes and behaviour on this ArcaOS)**; the Drv32 kit is not an option because of its licence (see Drv32-Assessment.md).
* **DMA and the IOMMU.** The ACPI tables include DMAR (VT-d). If the firmware has DMA remapping active for the CIO2, device DMA might be blocked or remapped. It is unknown whether the firmware leaves it enabled **(verify by reading the DMAR/VT-d state)**.
* **Test iterations.** Every driver change needs a reboot of ArcaMiix (about 1.5 minutes with `SETBM /B`, which you allowed). The tablet has no serial console, so traps are found from `POPUPLOG.OS2` and the driver log.
* **Safety.** CSI-2/CIO2 DMA writes into memory. A wrong DMA address could corrupt RAM, which is far more dangerous than the GPIO bits we have touched so far. Mitigation: allocate the buffers ourselves, check the addresses, small first steps, never DMA into memory we did not allocate.
* **Image quality.** No ISP means no lens-shading, noise reduction or tuned colour; software white balance and exposure give a usable but plain image.
* **Licence.** GPL-2.0-only, like the Wi-Fi drivers. Any Linux code or tables used must be credited in PROVENANCE.md.

## 5. Effort and risk (honest estimate)

| Phase | Risk | Rough effort |
|---|---|---|
| 0 references | low | a few sessions |
| 1 sensor streaming | low-medium | a few sessions |
| 2 one-frame capture | **high (can fail)** | the largest unknown; several sessions, may need many reboot cycles |
| 3 continuous capture | medium | several sessions |
| 4 picture pipeline + MJPEG | low-medium | several sessions |
| 5 polish | low | a few sessions |

The honest summary: a working picture is plausible, but not guaranteed; Phase 2 decides. The earlier I2C stages succeeded because they needed little hardware knowledge beyond the ACPI tables; CIO2 needs register-level details known only from the Linux driver.

## 6. Cheaper alternative

A USB UVC webcam works with Wim Brul's Webcam Server today (needs no development). It is worth keeping as the fallback if Phase 2 stalls.

## 7. Suggested next step

Phase 0 only: read the Linux CIO2 and sensor sources, produce a register map and a precise list of what Phase 2 must program. It needs no hardware and no reboot, and it tells us whether Phase 2 looks feasible before any DMA is attempted.

## 8. Status
* Phase 0 done 2026-11-18: see PHASE0-CIO2-REGMAP.md (register map, start-up sequence, FBPT format, sensor facts, DMAR decode, open questions). Linux sources used for reading are in `linux-refs/` (reference only).
* Phase 1 done 2026-11-18 (front OV2680, `i2cprobe stream`): power-up, PLL multiplier 69, 26-register global table, 800x600 binned mode (32 registers), colour-bar test pattern, stream-on; all 60 writes accepted, readbacks matched (0x0100, 0x3082, 0x3809, 0x380B, 0x5080), the chip ID still answered after 200 ms of streaming, stream-off and power-down clean, I2C2 back in D3. The sensor is now known to run; its frames are not received yet (no CSI-2 receiver code). Test tool: Projects\Drivers\MIIX-CAMERA\i2cprobe (mode `stream`).
* Phase 2 pre-checks done 2026-11-18 (driver 0x0103, `i2cprobe cio2`, read-only): CIO2 at 00:14.3 BAR0 0xB1710000 in D0 and answering; all ports and DMA idle; **VT-d translation OFF on both units**, so DMA is not blocked; D0I3C shows the low-power bit set (write RR first). See PHASE0-CIO2-REGMAP.md section 13. Next: the first receiver step.
* Phase 2 step 1 done 2026-11-18: CIO2 wakes from D0i3 with D0I3C <- 8 and returns with D0I3C <- 4 (driver 0x0104, tool `cio2wake`); no other register changed. Next: step 2, program port 1 (1 lane) registers with DMA still off.
* Phase 2 step 2 done 2026-11-18: port 1 receiver configured (1 lane, RAW10) and enabled with DMA off; after the OV2680 started streaming, the receiver raised "frame start with no DMA buffer" (OE status bit for port 1): the sensor's frames reach the CIO2. Next: step 3, DMA buffers and one captured frame.
* Phase 2 step 3 done 2026-11-18: **first DMA frame captured and decoded: correct colour bars** (800x600, front OV2680). Phase 2 gate passed. Next: real image (test pattern off), then Phase 3 continuous capture and Phase 4 pipeline (see PHASE0-CIO2-REGMAP.md section 16).
* Real image 2026-11-18: frames of a real (dark) scene captured and decoded (img_2_stretched.png). Needs light / longer exposure / software white balance. Rule: enable CIO2 receiver + DMA before the sensor streams. Next: lit-scene capture, software image pipeline, continuous capture.
* Software image pipeline prototype 2026-11-18 (isp.py): black level, demosaic, white balance, tone curve, denoise; frame averaging. See front_before_after.png. Next: port to C inside the Phase 4 program; capture in a lit scene; continuous capture.
* Phase 3 done 2026-12-11 on the new ArcaOS install (the Miix; MIIXMEM$ v0x0107 with a 4-frame ring = 609 pages, `i2cprobe video 20`): **600 frames in 20 s = 29.99 fps, 0 torn, 0 bad, 0 frame_num gaps, 0 restarts, copy avg 10 ms / max 12 ms**, front OV2680 800x600 RAW10. Real scene decoded (person, lamp, room): works, green cast and dark without white balance / exposure control. Read-back line `0x0100 MISMATCH` after the run is probably the stream already stopped (chip ID check ok). Next: C picture pipeline (black level, demosaic, white balance, gamma, auto exposure), PM app "Camera" (preview, snapshot, front/rear), rear OV5648 (CIO2 port 0, 2 lanes, sensor table), autofocus.
* Picture pipeline + app 2026-12-11: `MIIX-CAMERA\isp\` (isp.c: unpack RAW10, stats, gray-world WB, bilinear demosaic, gamma LUT, auto exposure; ispcli), `MIIX-CAMERA\camlib\` (camcap.c = camera library lifted from i2cprobe, camtest.c console test, camera.c = PM app "Camera": Start/Stop, Snapshot to CAMnnnn.BMP, Front/Rear button (rear disabled), capture thread + DosExitList power-down). Built with Open Watcom on the dev VM (`camlib\build.cmd` in a flat dir). camtest: 263 good frames in 12 s with live AE, 30 ms processing per frame. **PM app tested by Martin on the Miix: window, smooth live picture, snapshots, stop/close/restart all work.** PM windows cannot be started from the ssh session (SYS1806): Martin starts `C:\cam\camera.exe` himself. Next: rear OV5648 (CIO2 port 0, 2 lanes, sensor table), controls (exposure/gain/flip), DIVE, autofocus, a proper driver instead of the probe driver, install package.
* REAR CAMERA WORKS 2026-12-14: OV5648 (I2C 0x36, F0/F3/F13 pads, F14 rail), CIO2 port 0, 2 lanes, RAW10 800x600 (centred 2x-binned crop of the 2592x1944 array, VTS 1496, ~30 fps). Needed: MIIXMEM$ 0x0108 (port 0 register whitelist), camcap.c cam_select(1) + ov5648 tables (Linux ov5648.c values, PLL re-derived for 19.2 MHz: PLL1 pre 2 x88 = 844.8 MHz, link 211.2 MHz, PLL2 pre 2 x21; D-PHY settle clock 1217 data 1284). Colour-bar test pattern (0x503D) arrives intact; real picture (BGGR, correct colours) shown; out of focus: VCM 0x0C not driven yet. camtest args: `camtest [secs] [rear] [pattern] [bayer=N]`; the PM app has the Front/Rear button working (cam_select). Open: autofocus (VCM at 0x0C, DW9806B), larger frame (1280x960 needs a bigger capture area in MIIXMEM$), image flip/orientation, exposure above 1290 lines.
* AUTOFOCUS 2026-12-14: rear focus motor (SSDB says DW9806B, I2C 0x0C) does NOT take the DW9807 register protocol (3-byte register writes NACK, status reads constant 0x02); it takes the DW9714-style two-byte word: byte0 = [PD][flag][D9..D4], byte1 = [D3..D0][slew 0]; PD bit 0x80 = power down; position 0..1023; sharp for a page at ~30 cm at 0..~250. camcap.c: cam_set_focus/cam_focus_pos/cam_has_focus (moved 48 per cam_get_frame call; ramp down on stop). isp\af.c: contrast autofocus (sweep step 96, 200 ms settle, 2 frames/stop, fine +-64 step 32, re-trigger when sharpness < 55% of reference for 20 frames); isp_sharpness = gradient energy of the central half / mean^2. Rear image is MIRRORED left-right: isp_mirror_x in software. PM app: auto-focus on start of the rear camera, Focus button / F4, status line shows lens position. camtest: `camtest [secs] [rear] [af] [vcm|vcm1]`. Autofocus verified with a printed page (lens 224, text sharp); focus at infinity not yet checked.
* REAR 1280x960 2026-12-14: MIIXMEM$ 0x0109 (capture area sized for the largest frame: 391 pages per buffer incl. its LOP, 4 buffers = 1569 pages; CAPINIT "off" = pages per frame 150 or 390; CAP_FRAME_BYTES_MAX = 0x186000, NOT 0x185000 = 389 pages: first build was wrong), camcap.c geometry per camera (front 800x600, rear 1280x960 = Linux ov5648 1280x960 mode, whole array binned 2x2, 30 fps, VTS 1496; `cam_set_small(1)`/`camtest small` = the old zoomed 800x600), cam_get_frame now jumps to the NEWEST finished frame when behind (dropped counter) instead of working through the ring, ISP compiled with -ox (49 ms/frame at 1280x960 instead of 88 ms: ~12 fps). Remaining: copy of 1.6 MB through 32 KB ioctls (~26 ms), software processing; ideas: processing in its own thread, row-skipping, 8-bit packing.
* APP CONTROLS 2026-12-14: Camera app second row: Auto exp. checkbox (default on), Exp/Gain sliders (exponential, 101 steps; exp 1..1290 lines, gain 16..512), Mirror / Upside down (extra flips on top of the rear camera's natural orientation, isp_flip_y added), size button (rear 1280x960 / 800x600 zoomed; front fixed 800x600). Layout sized from the system font (GpiQueryFontMetrics/GpiQueryTextBox), static text/checkboxes get PP_BACKGROUNDCOLORINDEX = SYSCLR_DIALOGBACKGROUND (first version had white text backgrounds and clipped text). Layout verified by Martin; slider/flip/size behaviour test pending.
* SPEED 2026-12-14: rear 1280x960 per frame was copy 28 + unpack 12 + stats 6 + process 22 + mirror 2 ms in one thread (13 fps). Now: isp_unpack by 4-pixel blocks (2 ms), stats on half the rows (2 ms), isp_process with per-channel tables and per-row colour roles (19 ms), AF sharpness on a subsample and every third frame when not focusing; PM app = capture thread (only one touching I2C; cam_set_exposure_gain is now deferred and applied inside cam_get_frame, like the lens) + processing thread (newest finished frame wins, 3 raw buffers, mutex + event semaphore). camtest single-thread: ~17 fps rear; two-thread app expected near 30 (copy 28 ms is the floor). camtest prints per-stage times and cam_copy_ms_avg.
* FRONT 1600x1200 2026-12-14: MIIXMEM$ 0x010A (frame pages 150/390/600, 4 buffers x 601 pages = 9.6 MB contiguous at boot), OV2680 full-window table (no binning: 0x3814/15 = 0x11, 0x3820/21 = 0xC0/0x00, output 0x640 x 0x4B0, HTS 1704, VTS 1294), library geometry: front 1600x1200 with driver 0x010A+ (else 800x600), size button now works for both cameras. Colour bars intact; real picture fine. Single-thread camtest: copy 44 ms + process ~38 ms (~10 fps); the two-thread app should reach ~20 fps (copy 44 ms is the floor ~22 fps). ISP_MAXW/H = 1600x1200, CAM_MAX_* likewise (BSS in the app ~25 MB).
* PACKAGE 2026-12-14: `MIIX-CAMERA\release\MIIX-CAMERA-0.1.0.zip` (assembled by `MIIX-CAMERA\pkg\makepkg.py` from bin\, miixmem\, camlib\, isp\, i2cprobe\, pkg\ docs): bin (MIIXMEM.SYS 0x010B, CAMERA.EXE, CAMTEST.EXE, I2CPROBE.EXE), full source with BUILD-ALL.CMD (verified on the Dev VM: same sizes as the tested binaries), README, PROVENANCE, CHANGES, COPYING (GPL-2.0), INSTALL.CMD / UNINSTALL.CMD (REXX; tested on the Dev VM: install, idempotent second run, uninstall), doc\ research notes. The driver now refuses to load unless PCI 00:15.2 = 8086:9D62 and 00:14.3 = 8086:9D32 (verified on the VM: MIIXMEM$ absent). Pitfall found while testing: an unterminated quote in a REXX .CMD makes it exit silently with no output at all.
