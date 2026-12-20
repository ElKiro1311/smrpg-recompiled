@echo off
rem SMRPG Recomp: play.cmd with the flicker recorder on (docs/debug-hooks.md, LARECOMP_FLICKER).
rem Play as usual. After seeing a flicker press F8 within three seconds: the moments before it are saved.
rem Pictures and reports go to build\flicker\ (the last session's are moved to build\flicker-old-...).
rem The recorder keeps about 2 GB of pictures in memory and the game runs somewhat slower with it.
cd /d "%~dp0"
if exist build\flicker move build\flicker "build\flicker-old-%RANDOM%%RANDOM%" >nul
mkdir build\flicker
set LARECOMP_FLICKER=1
set LARECOMP_LOG_SKIPS=1
set LARECOMP_STEREO_LOG=1
echo Recording flickers. The log goes to build\flicker\log.txt
call "%~dp0play.cmd" > build\flicker\log.txt 2>&1
