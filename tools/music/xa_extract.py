# Decode one channel of an XA music file (4-bit stereo 37.8 kHz XA-ADPCM, raw 2352-byte sectors as
# tools/extract_disc.py stores them) to a WAV, up to its end-of-file sector.
# usage: python3 tools/music/xa_extract.py extracted/disc1/XA/MUSIC0.XA <channel> out.wav
# XA track n of the game = (file, channel) from the table at main 0x8009C94C: 0/1 = MUSIC0 ch0/ch1,
# 2/3 = MUSIC0 ch2/ch3 (disc 2 only), 4/5 = MUSIC1 ch0/ch1.
import sys,wave,struct,array
K=[(0,0),(60,0),(115,-52),(98,-55)]
def extract(path,chan,out):
    d=open(path,'rb').read(); n=len(d)//2352
    hist=[[0,0],[0,0]]; pcm=array.array('h')
    for i in range(n):
        s=d[i*2352:(i+1)*2352]; f,ch,sm,co=s[16:20]
        if ch!=chan or not sm&4: continue
        data=s[24:24+2304]
        for g in range(18):
            grp=data[g*128:(g+1)*128]
            L=[];R=[]
            for u in range(8):
                prm=grp[4+u]; sh=prm&0xF; flt=(prm>>4)&3; k0,k1=K[flt]; h=hist[u&1]
                outl=L if u%2==0 else R
                for j in range(28):
                    nib=(grp[16+j*4+u//2]>>((u&1)*4))&0xF
                    if nib>=8: nib-=16
                    v=((nib<<12)>>sh) + (h[0]*k0 + h[1]*k1 + 32)//64
                    v=max(-32768,min(32767,v)); h[1]=h[0]; h[0]=v; outl.append(v)
            for a,b in zip(L,R): pcm.append(a); pcm.append(b)
        if sm&0x80: break
    w=wave.open(out,'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(37800); w.writeframes(pcm.tobytes()); w.close()
    print(out, len(pcm)//2/37800, 's')
extract(sys.argv[1],int(sys.argv[2]),sys.argv[3])
