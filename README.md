# DRV-I2C-i2c-cam 0.2.1 - cameras of the Lenovo Miix 510-12ISK on ArcaOS

A small driver and a Presentation Manager program that show the **front and rear camera** of the Lenovo Miix 510-12ISK
(Skylake-LP) on ArcaOS, take snapshots and focus the rear camera.

This is one of two sibling projects: `DRV-I2C-i2c-cam` (cameras, device `I2CCAM$`) and `DRV-I2C-i2c-sensors` (sensors, device `I2CSEN$`).
The split follows the hardware, **one owner per I2C controller**: I2C0 sensors, I2C1 touch screen (Paul's `DRV-I2C-i2c-hid`), I2C2 cameras, I2C3 unused.

This is an experiment that works, not a finished camera stack: there is no camera API for other programs yet (see
"Limits").  License: GPL-2.0-only.  Source code is included in `src\`.

## What works

| | Front camera (OmniVision OV2680) | Rear camera (OmniVision OV5648) |
|---|---|---|
| Picture | 1600x1200 or 800x600 | 1280x960 or 800x600 (zoomed crop) |
| Speed | about 20 frames/s at 1600x1200, 30 at 800x600 | 25-30 frames/s at 1280x960 |
| Focus | fixed | automatic (contrast autofocus), button |
| Exposure | automatic or manual (exposure and gain sliders) | the same |
| Colour | software white balance, tone curve, mirror / flip | the same |

The program is called **Camera**: Start / Stop (F2), Snapshot (F3, saves `CAMnnnn.BMP` in the current directory), Front /
Rear, Focus (F4), Auto exposure checkbox with Exp and Gain sliders, Mirror, Upside down, picture size.

## Requirements

* **Lenovo Miix 510-12ISK only.**  The driver maps fixed physical addresses of that machine and does **not** check what
  machine it runs on: do not install it anywhere else.
* ArcaOS 5.1 (the machine runs the SMP kernel).  About 10 MB of RAM are set aside by the driver for the frame buffers.

## Install

1. Unzip this package, open a command window in its folder.
2. `INSTALL` (it asks before it changes anything; `INSTALL /Y` does not ask).  It
   * copies `I2CCAM.SYS` to the boot drive root and adds `DEVICE=C:\I2CCAM.SYS` to CONFIG.SYS (the old CONFIG.SYS is
     saved as `CONFIG.CAM`),
   * copies the programs to `C:\CAMERA` (or the directory you give: `INSTALL D:\CAMERA`),
   * creates a **Camera** program object on the desktop.
3. Reboot.  (Add `/V` to the DEVICE line if you want a line at boot confirming that the driver loaded.)
4. Start **Camera** from the desktop and press **Start**.

`UNINSTALL` removes the object, the CONFIG.SYS line and the files.

## If the computer does not start after the restart

The installer saved your old CONFIG.SYS as `CONFIG.CAM` (in the root of the boot drive).  At the boot logo press
**Alt+F1**, choose the command prompt, and run `copy C:\CONFIG.CAM C:\CONFIG.SYS` (or edit CONFIG.SYS and put `REM` in front
of the `DEVICE=C:\I2CCAM.SYS` line).  Then restart.  Please report what happened.

## Notes

* Only one program can use the cameras at a time.  If **Camera** says the pads are not in the powered-down state,
  another instance (or a crashed program) still holds the camera: close it, or reboot.  Camera and CAMTEST power the
  camera down by themselves when they end, also after a crash.
* The first seconds after **Start**: the picture is dark until the automatic exposure has settled; the rear camera
  focuses by itself, then watches the picture and focuses again when it gets blurred.
* Snapshots are 24-bit BMP files of the picture as shown (mirror / flip included).
* `CAMTEST.EXE` is a console test: `camtest [seconds] [rear] [pattern] [af] [small]` (pattern = the sensor's colour bars;
  `small` = the 800x600 mode).  `I2CPROBE.EXE` is the read-only probe that was used to find out how the cameras are wired
  (`i2cprobe` without arguments only reads).

## How it works (short)

The cameras are raw MIPI CSI-2 sensors without a hardware image processor.  The sensors are controlled over I2C bus 2
and powered through GPIO pads; the pictures arrive in the Intel CIO2 receiver (PCI 00:14.3) that writes them into
memory by DMA.  `I2CCAM.SYS` is a small driver that maps the few register windows, allows writes only to a short list of
registers, owns one block of memory for the DMA and builds all DMA structures itself, so a program cannot point the
receiver at other memory.  The program does everything else: sensor set-up, the receiver set-up, frame handling, the
picture processing (demosaic, white balance, tone curve), auto exposure and auto focus.

## A note on I2C transfers

The I2C controller ends a transfer when its command queue runs empty, so all the commands of one transfer must reach it without gaps.
`I2CCAM.SYS` 0x0101 has `CC_FN_WRCMDS` for that: one call that writes all commands with interrupts off and no read-back (the same fix
as in `DRV-I2C-i2c-sensors`, where reads were cut short while the machine was busy).  `camcap.c` uses it for every sensor and lens-motor
transfer; a write that is cut short would otherwise leave a sensor register wrong without any error.

## Limits

* No standard camera interface for other programs (no MJPEG stream, no video-for-OS/2): the driver is a probe driver for
  this program.  A real camera driver would be the next step.
* Picture processing is in software; the rear camera at 1280x960 uses most of one core.
* No video recording, no sound.  The accelerometer and the pen / touch screen are separate (see the I2C driver).

## Build

See `src\BUILD.md` (Open Watcom 2, NASM).  `src\BUILD-ALL.CMD` builds everything.

## Credits and licence

GPL-2.0-only (file `COPYING`).  Register values and sequences for the sensors and the receiver are facts taken from the
public Linux drivers (`ov2680.c`, `ov5648.c`, `ipu3-cio2.c`, `dw9714`-style lens motor); the code is original.  See
`PROVENANCE.md`.
