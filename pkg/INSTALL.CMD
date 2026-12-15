/* MIIX-CAMERA installer (REXX).  INSTALL [/Y] [target directory]    - see README.md */
call RxFuncAdd 'SysLoadFuncs', 'REXXUTIL', 'SysLoadFuncs'
call SysLoadFuncs

yes = 0
target = ''
args = arg(1)
do i = 1 to words(args)
   w = word(args, i)
   if translate(w) = '/Y' then yes = 1
   else target = w
end

boot = SysBootDrive()
if target = '' then target = boot'\CAMERA'
parse source . . me
here = left(me, lastpos('\', me) - 1)

if stream(here'\bin\I2CCAM.SYS', 'C', 'QUERY EXISTS') = '' then do
   say 'Cannot find' here'\bin\I2CCAM.SYS - run INSTALL from the unzipped package directory.'
   exit 1
end

say 'I2C-CAM 0.2.1 - Lenovo Miix 510-12ISK cameras'
say 'The driver is for the Lenovo Miix 510-12ISK ONLY - it does not check the machine type.'
say ''
say 'This will'
say '  - copy I2CCAM.SYS to' boot'\'
say '  - add the line DEVICE='boot'\I2CCAM.SYS to' boot'\CONFIG.SYS (the old file is saved as CONFIG.CAM)'
say '  - copy the programs to' target
say '  - create the Camera object on the desktop'
say ''
if \yes then do
   call charout , 'Continue (Y/N)? '
   pull ans
   if left(ans, 1) \= 'Y' then do
      say 'Nothing was changed.'
      exit 2
   end
end

/* files */
call SysMkDir target
'@copy "'here'\bin\I2CCAM.SYS" 'boot'\ > nul'
if rc \= 0 then do; say 'Cannot copy I2CCAM.SYS (rc' rc').'; exit 3; end
'@copy "'here'\bin\CAMERA.EXE" "'target'\" > nul'
'@copy "'here'\bin\CAMTEST.EXE" "'target'\" > nul'
'@copy "'here'\bin\I2CPROBE.EXE" "'target'\" > nul'
'@copy "'here'\README.md" "'target'\" > nul'
'@copy "'here'\COPYING" "'target'\" > nul'
'@copy "'here'\UNINSTALL.CMD" "'target'\" > nul'
say 'Files copied.'

/* CONFIG.SYS */
cfg = boot'\CONFIG.SYS'
found = 0
do while lines(cfg) > 0
   l = linein(cfg)
   if pos('I2CCAM.SYS', translate(l)) > 0 & left(strip(translate(l)), 7) = 'DEVICE=' then found = 1
end
call stream cfg, 'C', 'CLOSE'
/* the camera driver of the first generation was called MIIXMEM.SYS */
oldname = 0
do while lines(cfg) > 0
   l = linein(cfg)
   if pos('MIIXMEM.SYS', translate(l)) > 0 & left(strip(translate(l)), 7) = 'DEVICE=' then oldname = 1
end
call stream cfg, 'C', 'CLOSE'
if oldname then do
   say 'WARNING: CONFIG.SYS still loads the old camera driver MIIXMEM.SYS.  Put REM in front of that line (it must not run'
   say '         together with I2CCAM.SYS) and restart.'
end
if found then
   say 'CONFIG.SYS already loads I2CCAM.SYS - left as it is.'
else do
   '@copy 'cfg boot'\CONFIG.CAM > nul'                  /* always a fresh copy of the file as it is right now */
   call lineout cfg, 'DEVICE='boot'\I2CCAM.SYS'
   call stream cfg, 'C', 'CLOSE'
   say 'Added DEVICE='boot'\I2CCAM.SYS to CONFIG.SYS.'
end

/* desktop object */
setup = 'EXENAME='target'\CAMERA.EXE;STARTUPDIR='target';PROGTYPE=PM;OBJECTID=<I2CCAM_CAMERA>'
if SysCreateObject('WPProgram', 'Camera', '<WP_DESKTOP>', setup, 'REPLACE') then
   say 'Created the Camera object on the desktop.'
else
   say 'Could not create the desktop object: run' target'\CAMERA.EXE yourself.'

say ''
say 'Done.  Restart the computer, then start Camera from the desktop.'
say 'If the computer does not start: press Alt+F1 at the boot logo, open a command prompt and run'
say '   copy' boot'\CONFIG.CAM' boot'\CONFIG.SYS'
exit 0
