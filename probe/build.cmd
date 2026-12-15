@echo off
rem build.cmd - build i2cprobe.exe with Open Watcom 2 (run on ArcaOS). Output logged to make.out.
if "%WATCOM%" == "" set WATCOM=C:\WATCOM
set PATH=%WATCOM%\binp;%WATCOM%\binw;%PATH%
set INCLUDE=%WATCOM%\h;%WATCOM%\h\os2
set EDPATH=%WATCOM%\eddat

if exist i2cprobe.exe del i2cprobe.exe
if exist i2cprobe.obj del i2cprobe.obj

echo i2cprobe build > make.out
wcc386 -bt=os2 -mf -zq -w4 -e25 -zp8 -6s -od i2cprobe.c >> make.out 2>&1
if errorlevel 1 goto fail
wlink system os2v2 name i2cprobe file i2cprobe >> make.out 2>&1
if errorlevel 1 goto fail

echo BUILD OK >> make.out
type make.out
goto end

:fail
echo BUILD FAILED >> make.out
type make.out

:end
