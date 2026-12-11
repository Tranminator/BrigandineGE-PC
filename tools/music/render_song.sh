#!/bin/zsh
# Record song n (0..30, SE/BGMSEQ.BIN) as the game plays it: loads the u_slot4 save state (battle
# deploy screen), BRIG_BGM_FORCE=n, deploys so the battle music starts, records with BRIG_WAV and
# cuts the song out (75 s) to <out_dir>/songNN.m4a.
# usage: tools/music/render_song.sh <n> [out_dir=build/bgm]   (needs build/mtest/orig/u_slot4.state)
cd "$(dirname $0)/../.."; n=$1; OUT=${2:-build/bgm}; T=$OUT/tmp/r$n
rm -rf $T; mkdir -p $T/st $OUT; for i in 1 2 3 4 5 6 7 8 9 10; do cp build/mtest/orig/u_slot4.state $T/st/slot$i.state; done
BRIG_BGMTRACE=1 BRIG_BGM_FORCE=$n BRIG_WAV=$T/a.wav BRIG_SFX_VOLUME=0 BRIG_BGM_VOLUME=100 BRIG_FAKE_CAPTURE=1 BRIG_SCALE=1 \
  BRIG_INPUT="1600:2000,1700:2000,1800:2000,1900:2000,2000:2000,2100:2000,2200:2000" BRIG_KEYS="400:F9" \
  BRIG_SHOT_DIR=$T BRIG_SHOT_EVERY=6600 BRIG_SHOT_FROM=6600 BRIG_SHOT_TO=6600 BRIG_STATE_DIR=$T/st \
  BRIG_MEMCARD1=build/mtest/card.mcd BRIG_SKIP_MOVIES=1 ./build/cmake/brigandine "iso/Disc 1/"*.bin >/dev/null 2>$T/log.txt &
P=$!; for i in $(seq 1 400); do [ -f $T/shot_06600.bmp ] && break; sleep 1; done; sleep 1; kill $P; wait $P 2>/dev/null
s=$(grep "\[bgm\] seq 3 playing" $T/log.txt | head -1 | sed 's/.* wav \([0-9]*\).*/\1/')
[ -z "$s" ] && { echo "song $n: the battle music did not start (see $T/log.txt)"; exit 1; }
f=$OUT/song$(printf %02d $n)
/usr/bin/python3 - $T/a.wav $s $f.wav <<'PY'
import wave,sys
w=wave.open(sys.argv[1]); r=w.getframerate(); w.setpos(int(sys.argv[2])); d=w.readframes(r*75)
o=wave.open(sys.argv[3],'wb'); o.setnchannels(2); o.setsampwidth(2); o.setframerate(r); o.writeframes(d); o.close()
PY
afconvert -f m4af -d aac -b 192000 $f.wav $f.m4a && rm $f.wav
/usr/bin/python3 tools/music/bgm_match.py $T
