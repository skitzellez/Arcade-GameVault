#!/bin/bash
# gv_sweep3.sh "<title part>|<path part>" <name> [secs] <link part>: like gv_sweep2.sh, but opens the game's page with
# Game Vault's "gamepage:" test hook and then presses A (for games whose title matches other systems' games too).
cd /c/Users/GamerDad/XboxEmu/ArcadeLoader
export MSYS2_ENV_CONV_EXCL=XB_DIR
XB=/c/Users/GamerDad/XboxEmu/XemuUWP/tools/xb.py
S=out/sweep; secs=${3:-60}; want="$4"
L() { XB_FAMILY=GamerDad.ArcadeLoaderTest XB_DIR=/LocalState timeout 60 python -I $XB get arcade_log.txt "$(cygpath -w $S/$1)" >/dev/null 2>&1; }
GV() { printf '%s' "$1" > $S/autoplay.txt; XB_FAMILY=GamerDad.GameVault XB_DIR=/LocalState timeout 60 python -I $XB put "$(cygpath -w $S/autoplay.txt)" >/dev/null 2>&1; }
GVhas() { XB_FAMILY=GamerDad.GameVault XB_DIR=/LocalState timeout 60 python -I $XB ls 2>/dev/null | grep -q autoplay.txt; }
XB_FAMILY=GamerDad.ArcadeLoaderTest timeout 30 python -I $XB stop >/dev/null 2>&1
rm -f $S/$2.log $S/$2.png
GV "gamepage:$1"
XB_FAMILY=GamerDad.GameVault timeout 60 python -I $XB launch >/dev/null 2>&1
for i in $(seq 1 18); do timeout 10 tail -f /dev/null; GVhas || break; done
# SAFETY (12-13: a blind A started Crimson Skies): press A only when Game Vault took the request and found THIS game
if GVhas; then
  XB_FAMILY=GamerDad.GameVault XB_DIR=/LocalState timeout 60 python -I $XB rm autoplay.txt >/dev/null 2>&1
  echo "== $2: Game Vault never took the request (not pressing A)"; exit 0
fi
XB_FAMILY=GamerDad.GameVault XB_DIR=/LocalState timeout 60 python -I $XB get gamevault_log.txt "$(cygpath -w $S/_gv.log)" >/dev/null 2>&1
hook=$(grep -a "test hook: gamepage:" $S/_gv.log 2>/dev/null | tail -1)
echo "$hook" | grep -q -- "-> not found" && { echo "== $2: Game Vault did not find it (not pressing A)"; exit 0; }
echo "$hook" | grep -qF "${1%%|*}" || { echo "== $2: no confirmation in Game Vault's log (not pressing A)"; exit 0; }
case "$hook" in *"Arcade (TeknoParrot)"*) ;; *) echo "== $2: page is not a TP game: $hook (not pressing A)"; exit 0;; esac
timeout 4 tail -f /dev/null
GV "key:A"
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
XB_FAMILY=GamerDad.ArcadeLoaderTest timeout 30 python -I $XB stop >/dev/null 2>&1
