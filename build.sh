#!/usr/bin/env bash
# Builds the port from YOUR OWN disc image, in one go:
#   extract the disc -> disassemble (splat) -> recompile to C -> compile.
# macOS and Linux: run it in a terminal. Windows: run it in the MSYS2 "MINGW64" shell (see README).
#
#   ./build.sh                          # uses the first .bin in "iso/Disc 1/"
#   ./build.sh "path/to/Disc 1.bin"
#
# Nothing taken from the disc leaves this folder: extracted/, decomp/asm/ and build/ stay local
# and must not be shared.
set -euo pipefail
cd "$(dirname "$0")"

say()  { printf '\n\033[1m==> %s\033[0m\n' "$*"; }
fail() { printf '\n\033[31mError:\033[0m %s\n' "$*" >&2; exit 1; }

# ---- the disc ---------------------------------------------------------------------------------
DISC="${1:-}"
if [ -z "$DISC" ]; then
    for f in "iso/Disc 1/"*.bin; do [ -f "$f" ] && { DISC="$f"; break; }; done
fi
[ -n "$DISC" ] && [ -f "$DISC" ] || fail "no disc image. Put your Disc 1 .bin/.cue in \"iso/Disc 1/\", or give its path: ./build.sh \"path/to/disc1.bin\""

# ---- tools ------------------------------------------------------------------------------------
PY=""
for p in python3 python; do command -v "$p" >/dev/null 2>&1 && "$p" -c 'import sys; sys.exit(sys.version_info < (3, 9))' 2>/dev/null && { PY="$p"; break; }; done
[ -n "$PY" ] || fail "Python 3.9 or newer is needed."
command -v cmake >/dev/null 2>&1 || fail "CMake is needed (3.16 or newer)."
command -v git >/dev/null 2>&1 || fail "git is needed (CMake fetches Dear ImGui with it)."

# ---- 1. extract the disc ----------------------------------------------------------------------
if [ ! -f extracted/disc1/SLPS_026.61 ]; then
    say "Extracting $DISC"
    "$PY" -I tools/extract_disc.py "$DISC" extracted/disc1
fi
[ -f extracted/disc1/SLPS_026.61 ] || fail "SLPS_026.61 not found on the disc: is it Disc 1 of Brigandine: Grand Edition (SLPS-02661)?"

# the port is made for one EXE: the Japanese disc with the English patch applied
want=$(sed -n 's/^sha1: *//p' decomp/brigandine.yaml | head -1)
have=$("$PY" -c 'import hashlib, sys; print(hashlib.sha1(open(sys.argv[1], "rb").read()).hexdigest())' extracted/disc1/SLPS_026.61)
if [ "$have" != "$want" ]; then
    fail "this disc's EXE is not the one the port is built for (SHA-1 $have, expected $want).
       It needs SLPS-02661 Disc 1 with the community English translation patch applied.
       (Delete extracted/ before trying another image.)"
fi

# ---- 2. analysis tools (a local Python environment in .venv/) ---------------------------------
if [ ! -d .venv ]; then
    say "Setting up the analysis tools in .venv/"
    "$PY" -m venv .venv
fi
VPY=.venv/bin/python; [ -x "$VPY" ] || VPY=.venv/Scripts/python.exe
[ -x "$VPY" ] || fail "the Python environment in .venv/ is broken: delete .venv/ and run again."
"$VPY" -m pip install -q --disable-pip-version-check -r tools/requirements.txt

# ---- 3. disassemble ---------------------------------------------------------------------------
if [ ! -f decomp/asm/game.s ] || [ ! -f decomp/asm/over5/code.s ]; then
    say "Disassembling (splat)"
    (cd decomp && "../$VPY" -m splat split brigandine.yaml && for n in 1 2 3 4 5; do "../$VPY" -m splat split "over$n.yaml"; done)
fi

# ---- 4. recompile and compile -----------------------------------------------------------------
say "Recompiling the game's code to C"
"$PY" -I tools/recomp.py .

say "Compiling"
cmake -S . -B build/cmake -DCMAKE_BUILD_TYPE=Release
# (a second configure picks up the generated files, which CMake lists when it configures)
cmake -S . -B build/cmake >/dev/null
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)
cmake --build build/cmake -j "$JOBS"

EXE=build/cmake/brigandine; [ -f "$EXE.exe" ] && EXE="$EXE.exe"
say "Done: $EXE"
echo "Run it with:  $EXE \"$DISC\""
