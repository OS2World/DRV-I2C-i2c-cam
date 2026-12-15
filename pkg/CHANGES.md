# Changes

## 0.2.0 (2026-12-14) - first release of DRV-I2C-i2c-cam

The camera work of the MIIX-CAMERA experiment (0.1.0 / 0.1.1), moved into its own project and renamed so that the driver can grow to
more cameras and the sensors get their own project (DRV-I2C-i2c-sensors).

* The driver is now `I2CCAM.SYS` (device `I2CCAM$`, IOCtl category 0xB5, protocol version 0x0100).  It no longer maps the I2C0
  windows: I2C0 belongs to the sensors project.  A new boot driver: it replaces `MIIXMEM.SYS` and the old line must be removed from
  CONFIG.SYS.
* `CAMERA.EXE`, `CAMTEST.EXE`, `I2CPROBE.EXE` are the programs of 0.1.1 (front 1600x1200 / 800x600, rear 1280x960 / 800x600 with
  autofocus, auto / manual exposure, mirror / flip, snapshots) talking to `I2CCAM$`.
