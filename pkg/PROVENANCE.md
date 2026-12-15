# Provenance

License of this package: **GPL-2.0-only** (see `COPYING`).  Every source file carries an SPDX line.

## What is original

All program code (`src\miixmem`, `src\camlib`, `src\isp`, `src\i2cprobe`) was written for this project:

* `I2CCAM.SYS` is written from the IBM Physical Device Driver Reference (strategy commands, INIT, generic IOCtl,
  DevHelp AllocGDTSelector / PhysToGDTSelector / AllocPhys / VerifyAccess / Save_Message).  Its OS/2 header
  (`mm_os2dd.h`) and assembler stubs follow the same pattern as our RTL88EU driver (same project family, GPL-2.0).
* The picture pipeline (`isp.c`: unpacking of the CIO2's packed RAW10, statistics, gray-world white balance, demosaic,
  tone curve, auto exposure), the contrast autofocus (`af.c`) and the Presentation Manager program (`camera.c`) are new.

## Facts taken from public sources

The following are **register numbers, bit meanings and sequences**, i.e. facts about the hardware, read from the public
Linux kernel sources (GPL-2.0) and from the machine's own ACPI tables; our code was written from these facts, not copied:

| Source | Used for |
|---|---|
| Linux `drivers/media/i2c/ov2680.c` | OV2680 (front camera) PLL, global and mode register tables, exposure / gain registers, test pattern |
| Linux `drivers/media/i2c/ov5648.c` | OV5648 (rear camera) register map, mode tables (1280x960), MIPI and ISP set-up, exposure / gain. The PLL values were re-derived for the Miix's 19.2 MHz clock (Linux assumes 24 MHz). |
| Linux `drivers/media/pci/intel/ipu3/ipu3-cio2.c`, `ipu3-cio2.h` | CIO2 receiver registers, start-up sequence, FBPT / LOP DMA structures, D-PHY timing formula |
| Linux `drivers/media/pci/intel/ipu-bridge.c` | meaning of the ACPI SSDB fields (port, lanes, lens type) |
| Linux `drivers/media/i2c/dw9807-vcm.c` | tried for the rear lens motor; the motor turned out to take the DW9714-style two-byte word instead (found by experiment, see `doc\CAPTURE-NOTES.md`) |
| The machine's DSDT / SSDT (ACPI) | I2C addresses, GPIO pads, power-up order, lanes (decoded in `doc\ACPI-FINDINGS.md`) |

Everything else (the lens motor protocol, the ISP behaviour, the DMA safety design, the 1600x1200 and 1280x960 modes
on this hardware) was found by measurement on the Miix and is documented in `doc\`.

Nothing was copied from, or reverse engineered out of, any proprietary driver.  No IBM or Lenovo source code was used.
