#!/bin/sh
# bat_run.sh <n> [secs]: rebuild the PC loader, run Batman, show the log after the entry point
cd /c/Users/GamerDad/XboxEmu/ArcadeLoader
cmd //c ".\pcbuild_only.bat" > out/pcbuild.log 2>&1; grep -E " error " out/pcbuild.log | head -5
G="/c/Users/GamerDad/Desktop/TEST GAMES/New folder"; cd "$G"
(timeout ${2:-90} /c/Users/GamerDad/XboxEmu/ArcadeLoader/out/ArcadeLoaderPC.exe "$(cygpath -w "$G/sdaemon.exe")" > /c/Users/GamerDad/XboxEmu/ArcadeLoader/out/batman$1.txt 2>&1)
echo rc=$?
grep -v "missing:" /c/Users/GamerDad/XboxEmu/ArcadeLoader/out/batman$1.txt | sed -n '/entry point starts/,$p' | grep -v "asks for uxtheme\|asks for dwmapi" | tail -${3:-25}
