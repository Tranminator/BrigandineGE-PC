# The game's own list of its music: the extras menu "Music Memories" (OVER4.BIN, table at 0x800C29A4,
# 8 bytes per entry: title pointer, value; value < 100 = song in SE/BGMSEQ.BIN, >= 100 = XA track
# value - 100). Prints the list; with an out dir, also copies the renders (songNN.m4a from
# render_song.sh, xaN.m4a) to "<out>/Music Memories/NN - title (song n).m4a".
# usage (from the repo root): python3 tools/music/music_memories.py [build/bgm]
import struct,sys,os,shutil
d=open('extracted/disc1/OVER4.BIN','rb').read(); base=0x800B6838; o=0x800C29A4-base
out=sys.argv[1] if len(sys.argv)>1 else None
if out: os.makedirs(out+'/Music Memories',exist_ok=True)
for i in range(64):
    p,v=struct.unpack_from('<II',d,o+i*8)
    if not base<=p<base+len(d): break
    t=d[p-base:d.index(b'\0',p-base)].decode('latin1').strip('"').replace(',',', ')
    tag='XA %d'%(v-100) if v>=100 else 'song %d'%v
    print('%02d  %-44s %s'%(i+1,t,tag))
    src=out and os.path.join(out,'xa%d.m4a'%(v-100) if v>=100 else 'song%02d.m4a'%v)
    if src and os.path.exists(src): shutil.copy(src,'%s/Music Memories/%02d - %s (%s).m4a'%(out,i+1,t.replace('/','-'),tag))
