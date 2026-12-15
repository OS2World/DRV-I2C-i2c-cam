# ArcaMiix (Lenovo Miix 510-12ISK) - ACPI findings for the cameras
Dumped 2026-11-18 with C:\sys\bin\ACPIDUMP.EXE (38 tables). Tables split into *.aml files in this folder (DSDT is 154,570 bytes).

## Cameras (from DSDT, all on I2C2 = Intel Serial IO controller PCI 8086:9D62)
| ACPI name | _HID | Sensor | I2C addr (7-bit) | Role |
|---|---|---|---|---|
| CAM0 | OVTI5648 | OmniVision OV5648, 5 MP | 0x36 | rear |
| CAM0 (2nd I2C resource) | - | focus actuator (likely VCM) | 0x0C | rear autofocus |
| CAM1 | OVTI2680 | OmniVision OV2680, 2 MP | 0x10 | front |
Power/clock: PMI0 / PMI1 devices, _HID INT3472 (Intel camera power-and-clock controller), controlled through GPIO controller \_SB.PCI0.GPI0.
Camera control device: SKC0, _HID INT3470 (SSDT 8CEEF000). Data path: CSI-2 host PCI 8086:9D32 and Imaging Unit PCI 8086:1919.

## Other I2C devices in the DSDT
I2C0: touchpad HID (addr 0x18-ish), I2C1: touch panel HID (0x4C) and a device at 0x6E, I2C3: SX9500-type sensor at 0x28.

## Stage A results (2026-11-18)
Tools: ACPI Toolkit 3.23 (88watts.net; sample acpitree.c needed a 3-line header fix) built with Open Watcom on the dev VM; `acpitree.exe` run on ArcaMiix
(read-only; ACPI.PSD walked the namespace, output C:\acpitree.txt on ArcaMiix, 244 KB). iasl is not available for Windows any more (ACPICA stopped Windows binaries in 2026-09); AML was read directly.

Live namespace facts:
* GPIO controller `\_SB.PCI0.GPI0` (HID INT344B): MMIO 0xFDAF0000, 0xFDAE0000, 0xFDAC0000 (64 KB each), IRQ 14.
* CIO2 (HID INT343E, the CSI-2 side): MMIO 0xFE400000 (64 KB), IRQ 0; TERM (INT343D) MMIO 0xFE03C000.
* I2C2 (ADR 0x150002): methods _PSC, _PS0, _PS3, _DSM, link name LINK. No resources of its own (the OS reads its BARs from PCI).
* PMI0/PMI1 (INT3472): methods _CRS, _STA, CLDB, _INI, _DSM; CAM0/CAM1: _CRS, _STA, SSDB, _DSM, _DEP, _PLD. The older ACPI decoder in ACPI.PSD prints their GPIO and I2C resources as "unknown type", so pins were decoded from the DSDT bytes.

GPIO pins named in the camera tables (DSDT GpioIo descriptors, source \_SB.PCI0.GPI0, global pin numbers):
| Power device | Sensor | Pins |
|---|---|---|
| PMI0 | rear OV5648 | 120, 123, 133, 134 |
| PMI1 | front OV2680 | 121, 122, 143 |
Likely mapping to Skylake-LP pad names (from memory of the Linux sunrisepoint numbering, TO VERIFY): 120..143 = GPP_F0..GPP_F23, i.e. 120/121/122/123 = F0-F3, 133/134 = F13/F14, 143 = F23. GPP_F would sit in the 0xFDAC0000 community.
What each pin does (power enable, reset/powerdown, clock enable, LED) and its polarity and delay are still unknown: they are in the INT3472 _DSM/CLDB methods (AML code), not in the descriptors.

## Decoded camera power/config methods (DSDT, 2026-11-18)
AML read by hand from DSDT_8CEB8000.aml (PMI0 at 0x22669, PMI1 at 0x229f2, CAM0/CAM1 SSDB at 0x2282c/0x22b70).

**INT3472 CLDB** (Intel "control logic" block): version 0, control_logic_type 1 = *discrete* (plain GPIO pins, no PMIC chip), id 0 (PMI0) / 1 (PMI1), sensor SKU 0x20.

**INT3472 _DSM**, UUID 79234640-9E10-4FEA-A5C1-B5AA8B19756F (the pin-description UUID): func 1 = pin count, func N+1 = description of pin N.
Each value: bits 7:0 = pin function type, bits 15:8 = global pin number, bit 31 = invert flag (0 here); bits 24-30 read 0x01 and I do not know their meaning.
Type codes (from memory of the Linux int3472 driver, TO VERIFY): 0x00 reset, 0x01 powerdown, 0x0B power-enable, 0x0C clock-enable.
| Device | Sensor | GPIO (global pin = pad) | Function |
|---|---|---|---|
| PMI1 | front OV2680 | 121 (GPP_F1) | reset |
| PMI1 | front OV2680 | 122 (GPP_F2) | clock-enable |
| PMI1 | front OV2680 | 143 (GPP_F23) | powerdown |
| PMI0 | rear OV5648 | 120 (GPP_F0) | reset |
| PMI0 | rear OV5648 | 123 (GPP_F3) | clock-enable |
| PMI0 | rear OV5648 | 133 (GPP_F13) | powerdown |
| PMI0 | rear OV5648 | 134 (GPP_F14) | power-enable |
All pins are GpioIo, consumer, output-only, no pull, source \_SB.PCI0.GPI0. The front camera has no power-enable pin of its own.

**PMI _INI**: for every one of these pins calls SHPO(pad, 1) then SPMV(pad, 0). The pad id is 0x0205xxxx: community 2, group 5 (GPP_F), pad xxxx, which confirms the global-pin = GPP_F mapping.
* SHPO: sets the pad's bit in the group's Host Software Ownership register to 1 (the OS, not ACPI, owns the pad).
* SPMV: writes the pad-mode field (DW0 bits 12:10) = 0 = GPIO mode. (Pad config register base = group PCFG offset + 8 bytes per pad.)
So _INI only takes the pins over as GPIOs; it does NOT power anything. Power-up is done by the OS driver with the pin functions above.

**SSDB** (sensor config): both MCLK = 19,200,000 Hz. CAM0 rear: CSI-2 link 0, 2 lanes, focus-actuator type 6. CAM1 front: CSI-2 link 1, 1 lane, no actuator.
**CAM _DSM**: module id strings GEFF150023R (rear) and GNDF140809R (front); the I2C-device UUID 26257549-9271-4CA4-BB43-C4899D5A4881 lists bus 2 with addresses 0x36 and 0x0C (rear), 0x10 (front).
The _DSM and _INI methods have no timing: delays and the order of the pin changes are not in ACPI; they come from the sensor datasheet.

## I2C2 power methods and live values (2026-11-18)
* `_PSC` = GETD, `_PS0` = LPD0, `_PS3` = LPD3, all with argument SB12 = address of the controller's PCI config space in ECAM. They touch nothing but one register:
  config offset 0x84 (PCI Power Management control/status, capability at 0x80).
  LPD0: PMCSR = PMCSR & 0xFFFF7FFC (power state D0, clear PME status); LPD3: PMCSR = 3 (D3hot); GETD: returns PMCSR & 3.
  So ACPI does NOT write any LPSS private register (reset release at BAR0+0x200/0x204, clock) - that is done by the OS serial-IO driver, so our probe must do it.
* Live values read with the toolkit's evaluate.exe (read-only): I2C2._PSC = 3 (D3, off). GNVS: SB02 = 0xB1745000 (I2C2 BAR0, 4 KB: DesignWare at +0x000, LPSS private at +0x200),
  SB12 = 0xE00AA000 (config space; ECAM base 0xE0000000 from MCFG + bus 0 dev 21 fn 2; PMCSR therefore at physical 0xE00AA084). SB03/SB13 (I2C3) = 0xB1746000 / 0xE00AB000.
* Firmware I2C timing counts (GNVS): SS HCNT 0x210, LCNT 0x280, SDA hold 0x1E; FM (400 kHz) HCNT 0x80, LCNT 0xA0, SDA hold 0x1E; FM+ HCNT 0x30, LCNT 0x40, SDA hold 0x1E.
  The camera I2C resources ask for 400000 Hz, so use the FM values; their sum (288) at 400 kHz implies an I2C source clock near 115-120 MHz.

## GPIO register addresses (GADR decoded, 2026-11-18)
AML helpers: GGRP(id) = (id & 0x00FF0000) >> 16 = group; GNMB(id) = id & 0xFFFF = pad in group;
GADR(group, table) = SBRG + GCOM[PCHS==2 ? 0 : 1][group] + table[PCHS==2 ? 0 : 1][group].
Live: PCHS = 2 (PCH-LP, the first table row), SBRG = 0xFD000000 (P2SB sideband base).
Skylake-LP group order: 0 GPP_A, 1 GPP_B, 2 GPP_C, 3 GPP_D, 4 GPP_E, 5 GPP_F, 6 GPP_G, 7 GPD.
Community offset (GCOM row 0): A,B = 0xAF0000; C,D,E = 0xAE0000; F,G = 0xAC0000; GPD = 0xAD0000 (GPD is not in the GPI0 resources).
Pad-config offset PCFG: A 0x400, B 0x4C0, C 0x400, D 0x4C0, E 0x580, F 0x400, G 0x4C0, GPD 0x400. Host-software-ownership HOWN: A 0xD0, B 0xD4, C 0xD0, D 0xD4, E 0xD8, F 0xD0, G 0xD4, GPD 0xD0.
Also in the DSDT (not needed yet): POWN (pad ownership, F = 0x20), GPEO.

GPP_F is in community 0xAC, base 0xFD000000 + 0xAC0000 = **0xFDAC0000** (inside the GPI0 resource 0xFDAC0000/64 KB).
* HOSTSW_OWN for group F: 0xFDAC00D0, one bit per pad (bit n = GPP_Fn; 1 = host software owns the pad).
* Pad n DW0 = 0xFDAC0400 + 8n, DW1 = DW0 + 4.
| Camera | Function | Pad | DW0 address |
|---|---|---|---|
| front OV2680 | reset | F1 | 0xFDAC0408 |
| front OV2680 | clock-enable | F2 | 0xFDAC0410 |
| front OV2680 | powerdown | F23 | 0xFDAC04B8 |
| rear OV5648 | reset | F0 | 0xFDAC0400 |
| rear OV5648 | clock-enable | F3 | 0xFDAC0418 |
| rear OV5648 | powerdown | F13 | 0xFDAC0468 |
| rear OV5648 | power-enable | F14 | 0xFDAC0470 |
Pad DW0 bit layout (public Intel PCH pad format, from memory of the Linux pinctrl-intel driver, TO VERIFY): bit 0 = TX state (output level), bit 1 = RX state (input level), bit 8 = TX disable, bit 9 = RX disable, bits 12:10 = pad mode (0 = GPIO; matches SPMV).
Reading these DW0 registers is harmless and shows what the firmware left on each pin.

## Stage B result (2026-11-18): I2C2 is up, the bus works
MIIXMEM.SYS (3 fixed 4 KB windows through PhysToGDTSelector) installed on ArcaMiix: DEVICE=C:\MIIXMEM.SYS /V, backup C:\CONFIG.SYS.pre-miixmem. `i2cprobe up` result:
* PCI: PMCSR D3 -> D0 (same as _PS0), Command 0 -> 0x0006. LPSS private RESETS (BAR0+0x204) was 0 and all DesignWare registers read 0 until it was set to 3; then
  IC_COMP_TYPE = 0x44570140, IC_COMP_VER = 0x3132312A ("1.21*"), IC_COMP_PARAM_1 = 0x003F3FEE, IC_STATUS = 6 (idle). LPSS CLOCK_PARAMS (+0x200) stayed 0 and the controller still worked.
* 400 kHz timing (HCNT 0x80, LCNT 0xA0, SDA hold 0x1E) accepted; scan of 0x08-0x77 with the sensors unpowered: only 0x0C ACKs (read 0x00).
  0x0C is the rear camera's focus actuator; the rear power-enable pad (F14) is already high, so its rail is on. 0x36 (OV5648) and 0x10 (OV2680) NACK: their reset/clock/powerdown pins are still in the "off" state.
* `i2cprobe down` restores D3 / Command 0 (verified by a following read-only run).

## Pin polarity and front-camera power-up sequence (2026-11-18, from Linux sources)
Sources: Linux drivers/platform/x86/intel/int3472/discrete.c and drivers/media/i2c/ov2680.c (read from raw.githubusercontent.com, master).
* _DSM value bits 31:24 = "sensor on value" (here 0x01 for every pin = the pin is active-high as given); bits 15:8 = pin; bits 7:0 = type.
  Linux defaults: reset and powerdown are ACTIVE_LOW (asserted = pin low, released = pin high); clk-enable and power-enable are ACTIVE_HIGH (on = pin high). No quirk entry exists for OVTI2680/OVTI5648.
  Consistent with what we read: rear power-enable F14 is high (rail on); front reset F1, powerdown F23 and clk-enable F2 are all low = reset asserted, powered down, clock off.
* OV2680 Linux driver (it only uses "powerdown", not "reset"): power_up = powerdown pin released (logical 0), wait 5-10 ms, then enable xvclk. Chip ID: 16-bit register 0x300A = 0x2680.
Proposed front-camera sequence (pads in GPP_F, bit 0 of DW0 = output level, only that bit is touched):
  1. F23 (powerdown)  low -> HIGH, wait 10 ms        [0xFDAC04B8]
  2. F2  (clk-enable) low -> HIGH, wait 10 ms        [0xFDAC0410]
  3. read I2C 0x10, register 0x300A/0x300B (expect 0x26 0x80)
  4. if no ACK: F1 (reset) low -> HIGH [0xFDAC0408], wait 10 ms, read again
  5. always finish with the reverse: F1 low, F2 low, F23 low.

## Stage C result (2026-11-18): FRONT CAMERA ANSWERS
Driver MIIXMEM.SYS 0x0101 (GPP_F writes whitelisted to the output level of F1/F2/F23) on ArcaMiix; `i2cprobe front`:
* Start state F23=F2=F1=0. F23 (powerdown) -> HIGH, 10 ms; F2 (clock enable) -> HIGH, 10 ms; I2C read at 0x10, register 0x300A/0x300B = 0x26 0x80 = **0x2680 = OmniVision OV2680**. The reset fallback (F1) was not needed.
* Always-power-down afterwards: F1, F2, F23 back to low; I2C2 restored to D3.
Confirms: pin roles, polarities (powerdown released = high, clock enable = high), the 19.2 MHz clock coming from the clk-enable pin (no PMC programming needed), and I2C2 timing.
Next: rear OV5648 (0x36; F13 powerdown, F3 clock enable, F0 reset, F14 power-enable already high; Linux ov5648 driver sequence to be checked), then the CSI-2 receive side (CIO2 0xFE400000, imaging unit) which is the large part.

## Rear camera result (2026-11-18): REAR CAMERA ANSWERS
Driver 0x0102 (adds writes to the output level of F0, F3, F13; F14 never writable). `i2cprobe rear`: start F14=1 (rail on), F3=F0=F13=0.
Sequence (Linux ov5648.c): 10 ms, F3 (clock enable) HIGH, 5 ms, F0 (reset) HIGH, F13 (powerdown) HIGH, 25 ms, I2C 0x36 reg 0x300A/0x300B = 0x56 0x48 = **0x5648 = OmniVision OV5648**.
Then F13, F0, F3 back to low (F14 untouched), I2C2 restored to D3 (verified by a read-only run). Both camera sensors are now proven reachable over I2C.
