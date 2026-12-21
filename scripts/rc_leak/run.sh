#!/bin/bash
# Light leak check of the radiance cascades : leak.world is two closed rooms split by a 0.2 m wall, a lamp in room A only, no sky, no ambient.
# Room B must stay black. Run from the build directory after copying leak.world to example_project/resources/ ; prints the mean level (0-255) of room B's screenshot : 0 is no leak.
# usage : scripts/rc_leak/run.sh [console commands...]   e.g. "gi.settings quality=high"
set -e
out="$(cygpath -m "${TMPDIR:-/tmp}" 2>/dev/null || echo "${TMPDIR:-/tmp}")/rc_leak"
mkdir -p "$out"
{ echo "0 timescale 0"; echo "0 render.taa off"; echo "0 gi.model ${MODEL:-rc}"; for c in "$@"; do echo "0 $c"; done
  echo "600 render.camera ${VIEWB:-4 2 0 0 2 0 70}"; echo "800 render.screenshot \"$out/roomB.png\""; } > "$out/script.txt"
./ShardGame.exe --project ../example_project/example_project.json --api opengl --world ${WORLD:-leak.world} --frames 850 --width 640 --height 360 --vsync 1 --script "$out/script.txt" > "$out/log.txt" 2>&1
python ../scripts/mean_level.py "$out/roomB.png"
