# Changes

## 0.2.1 (2026-12-14)

* `I2CCAM.SYS` 0x0101: new IOCtl `CC_FN_WRCMDS` writes all commands of an I2C transfer to the controller in one call, interrupts off, no
  read-back.  `camcap.c` uses it for all sensor register reads / writes and for the lens motor (with an older driver it falls back to one
  call per command).  Same fix as for the accelerometer in DRV-I2C-i2c-sensors 0.1.1: a transfer whose commands arrive with gaps is
  ended early by the controller; for a register write that means a silently wrong sensor setting.

## 0.2.0 (2026-12-14) - first release of DRV-I2C-i2c-cam

The camera work of the MIIX-CAMERA experiment (0.1.0 / 0.1.1), moved into its own project and renamed so that the driver can grow to
more cameras and the sensors get their own project (DRV-I2C-i2c-sensors).

* The driver is now `I2CCAM.SYS` (device `I2CCAM$`, IOCtl category 0xB5, protocol version 0x0100).  It no longer maps the I2C0
  windows: I2C0 belongs to the sensors project.  A new boot driver: it replaces `MIIXMEM.SYS` and the old line must be removed from
  CONFIG.SYS.
* `CAMERA.EXE`, `CAMTEST.EXE`, `I2CPROBE.EXE` are the programs of 0.1.1 (front 1600x1200 / 800x600, rear 1280x960 / 800x600 with
  autofocus, auto / manual exposure, mirror / flip, snapshots) talking to `I2CCAM$`.
