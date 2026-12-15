# Building

Open Watcom 2.0 on ArcaOS; the driver's three assembler files need **NASM**.  Set `WATCOM` (default `C:\WATCOM`).

```
BUILD-ALL
```

`BUILD-ALL.CMD` (in the package root `src\`) builds and copies to `bin\`:

| Directory | Result |
|---|---|
| `driver\` | `I2CCAM.SYS` (16-bit: `wcc -bt=os2 -2 -zu -zp1 ...`, NASM for `mm_*.asm`, `wlink` with `i2ccam.lnk`) |
| `app\` + `isp\` | `CAMERA.EXE`, `CAMTEST.EXE` (32-bit; `camcap.c` camera library, `isp.c` / `af.c` picture pipeline) |
| `probe\` | `I2CPROBE.EXE` (read-only probe) |

* `driver\i2ccam.h` is the interface between driver and programs; `app\i2ccam.h` and `probe\i2ccam.h` are copies (keep them identical).
* `app\camcap.c` is the heart of the programs: sensor power-up through the GPIO pads, I2C bus 2 through the driver's register
  window, CIO2 receiver set-up for port 1 (front) or port 0 (rear), frame readout, lens motor.  Only the thread that calls
  `cam_get_frame` touches the I2C bus.
* The register values come from public Linux sources; see `PROVENANCE.md` and `doc\`.
