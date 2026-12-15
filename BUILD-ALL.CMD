@echo off
rem BUILD-ALL.CMD - builds I2CCAM.SYS, CAMERA.EXE, CAMTEST.EXE and I2CPROBE.EXE from this source tree.
rem Needs Open Watcom 2.0 (WATCOM environment variable, default C:\WATCOM) and NASM (for the driver).  See README.md.
rem Run it from this directory; the results are copied to the bin directory.  Log: build-all.log
if "%WATCOM%" == "" set WATCOM=C:\WATCOM
echo BUILD-ALL > build-all.log
if "%OUT%" == "" set OUT=%CD%\bin
if not exist "%OUT%" mkdir "%OUT%"

rem --- the driver (16-bit, wcc + nasm + wlink) ---
cd driver
call build.cmd >> ..\build-all.log 2>&1
if exist I2CCAM.SYS copy I2CCAM.SYS "%OUT%\" > nul
cd ..

rem --- the programs: app + isp sources are compiled together in a work directory ---
if not exist work mkdir work
copy app\*.c work\ > nul
copy app\*.h work\ > nul
copy app\build.cmd work\ > nul
copy isp\isp.c work\ > nul
copy isp\isp.h work\ > nul
copy isp\ispbmp.c work\ > nul
copy isp\af.c work\ > nul
cd work
call build.cmd >> ..\build-all.log 2>&1
if exist camera.exe copy camera.exe "%OUT%\" > nul
if exist camtest.exe copy camtest.exe "%OUT%\" > nul
cd ..

rem --- the probe ---
cd probe
call build.cmd >> ..\build-all.log 2>&1
if exist i2cprobe.exe copy i2cprobe.exe "%OUT%\" > nul
cd ..

type build-all.log
dir "%OUT%"
