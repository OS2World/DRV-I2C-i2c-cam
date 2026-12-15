@echo off
rem build.cmd - build camera.exe and camtest.exe with Open Watcom 2.  Run it in a flat directory that holds camlib\* and isp\isp.c, isp.h, ispbmp.c, af.c
rem (..\BUILD-ALL.CMD sets that up).  Log: make.out
if "%WATCOM%" == "" set WATCOM=C:\WATCOM
set PATH=%WATCOM%\binp;%WATCOM%\binw;%PATH%
set INCLUDE=%WATCOM%\h;%WATCOM%\h\os2
set EDPATH=%WATCOM%\eddat
if exist camtest.exe del camtest.exe
if exist camera.exe del camera.exe
echo camlib build > make.out
for %%f in (camcap camtest camera) do wcc386 -bt=os2 -mf -zq -w4 -e25 -zp4 -6s -fp6 -fpi87 -od %%f.c >> make.out 2>&1
rem picture processing is pure arithmetic: optimise it (the hardware-access file stays unoptimised)
for %%f in (isp ispbmp af) do wcc386 -bt=os2 -mf -zq -w4 -e25 -zp4 -6s -fp6 -fpi87 -ox -oh %%f.c >> make.out 2>&1
wlink system os2v2 name camtest file camtest,camcap,isp,ispbmp,af >> make.out 2>&1
wlink system os2v2_pm name camera file camera,camcap,isp,ispbmp,af >> make.out 2>&1
if exist camera.exe (echo BUILD OK >> make.out) else (echo BUILD FAILED >> make.out)
type make.out
