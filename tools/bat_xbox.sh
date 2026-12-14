#!/bin/sh
# bat_xbox.sh <name> [install] [secs]: (install dist appx,) start Batman from Game Vault by its path, keep log + shot
cd /c/Users/GamerDad/XboxEmu/ArcadeLoader
export MSYS_NO_PATHCONV=1 MSYS2_ENV_CONV_EXCL=XB_DIR
P=/c/Users/GamerDad/AppData/Local/Programs/Python/Python312/python.exe; XB=../XemuUWP/tools/xb.py; S=out/sweep
if [ "$2" = install ]; then XB_FAMILY=GamerDad.ArcadeLoaderTest $P -I $XB install "$(cygpath -w dist/ArcadeLoader_x64.appx)" | tail -1; fi
XB_FAMILY=GamerDad.ArcadeLoaderTest $P -I $XB stop >/dev/null 2>&1
XB_FAMILY=GamerDad.ArcadeLoaderTest XB_DIR=/LocalState $P -I $XB rm arcade_log.txt >/dev/null 2>&1
XB_FAMILY=GamerDad.GameVault $P -I $XB launch >/dev/null; sleep 15
printf 'smb://192.168.1.69/XboxGames/New folder/sdaemon.exe' > $S/autoplay.txt
XB_FAMILY=GamerDad.GameVault XB_DIR=/LocalState $P -I $XB put "$(cygpath -w $S/autoplay.txt)" >/dev/null
sleep ${3:-90}
XB_FAMILY=GamerDad.ArcadeLoaderTest XB_DIR=/LocalState $P -I $XB get arcade_log.txt "$(cygpath -w $S/$1.log)" >/dev/null
$P -I $XB shot "$(cygpath -w $S/$1.png)" >/dev/null
grep -a "^=== " $S/$1.log | tail -1
grep -av "missing:\|uxtheme\|dwmapi\|Unhandled32)" $S/$1.log | sed -n '/entry point starts/,$p' | cut -c1-200 | tail -${4:-30}
