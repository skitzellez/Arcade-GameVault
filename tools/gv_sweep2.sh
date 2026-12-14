#!/bin/bash
# gv_sweep2.sh "<title part>" <name> [secs] <link part>: stops the arcade loader, starts Game Vault, asks it (autoplay.txt)
# to play the game, waits (up to 4 min) until the loader's log says it was started by a link naming <link part>, waits
# [secs] more, then keeps a screenshot + the loader's log in out/sweep/<name>.* and stops the loader.
cd /c/Users/GamerDad/XboxEmu/ArcadeLoader
export MSYS2_ENV_CONV_EXCL=XB_DIR
XB=/c/Users/GamerDad/XboxEmu/XemuUWP/tools/xb.py
S=out/sweep; secs=${3:-60}; want="$4"
L() { XB_FAMILY=GamerDad.ArcadeLoaderTest XB_DIR=/LocalState timeout 60 python -I $XB get arcade_log.txt "$(cygpath -w $S/$1)" >/dev/null 2>&1; }
XB_FAMILY=GamerDad.ArcadeLoaderTest timeout 30 python -I $XB stop >/dev/null 2>&1
rm -f $S/$2.log $S/$2.png
printf '%s' "$1" > $S/autoplay.txt
XB_FAMILY=GamerDad.GameVault XB_DIR=/LocalState timeout 60 python -I $XB put "$(cygpath -w $S/autoplay.txt)" >/dev/null 2>&1
XB_FAMILY=GamerDad.GameVault timeout 60 python -I $XB launch >/dev/null 2>&1
ok=0
for i in $(seq 1 24); do
  timeout 10 tail -f /dev/null
  L _probe.log
  grep -a "started by a link" $S/_probe.log 2>/dev/null | tail -1 | grep -qiF "$want" && { ok=1; break; }
done
[ $ok = 1 ] || echo "== $2: NOT STARTED by Game Vault in 4 min"
for i in $(seq 1 $((secs/10))); do timeout 10 tail -f /dev/null; done
L $2.log
cd /c/Users/GamerDad/XboxEmu/XemuUWP/tools && timeout 60 python -I xb.py shot "$(cygpath -w /c/Users/GamerDad/XboxEmu/ArcadeLoader/$S/$2.png)" >/dev/null 2>&1
cd /c/Users/GamerDad/XboxEmu/ArcadeLoader
echo "== $2: $(grep -a 'started by a link' $S/$2.log | tail -1 | sed 's/.*TeknoParrot)//' | cut -c1-80)"
grep -a "presents in\|exception\|missing:\|ended\|NAS:" $S/$2.log | tail -4 | cut -c1-170
XB_FAMILY=GamerDad.ArcadeLoaderTest timeout 30 python -I $XB stop >/dev/null 2>&1
