@echo off
rem SPDX-License-Identifier: GPL-2.0-only
rem I2CCAM.SYS build: Open Watcom 16-bit C + NASM + wlink. Run on ArcaOS in the driver directory. Log: build.log
set WATCOM=C:\WATCOM
set PATH=C:\WATCOM\binp;C:\usr\bin;%PATH%
set INCLUDE=
echo build start > build.log
for %%f in (mm_hdr mm_lib mm_end) do nasm -f obj %%f.asm -o %%f.obj >> build.log 2>&1
wcc -bt=os2 -2 -obilmr -s -ze -zl -zq -zff -zgf -ms -wx -zp1 -zu -j i2ccam.c >> build.log 2>&1
wlink @i2ccam.lnk >> build.log 2>&1
echo build done >> build.log
dir I2CCAM.SYS >> build.log
type build.log
