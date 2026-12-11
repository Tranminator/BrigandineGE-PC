# Which song each logged sequence is: reads BRIG_BGMTRACE lines ("[bgm] seq N playing ... sig <hex>")
# from <run_dir>/log.txt and finds the signature in SE/BGMSEQ.BIN (song number) or SE/SE.BIN.
# usage (from the repo root): python3 tools/music/bgm_match.py <run_dir> [...]
import sys,re,glob,os
d=open('extracted/disc1/SE/BGMSEQ.BIN','rb').read()
pos=[m.start() for m in re.finditer(b'pQES',d)]
others={f:open(f,'rb').read() for f in ['extracted/disc1/SE/SE.BIN']}
def find(sig):
    b=bytes.fromhex(sig); i=d.find(b)
    if i>=0:
        k=max(j for j,p in enumerate(pos) if p<=i); return 'BGM #%d%s'%(k, '' if i==pos[k]+0x10 else ' (+%x)'%(i-pos[k]))
    for f,x in others.items():
        i=x.find(b)
        if i>=0: return '%s @%x'%(os.path.basename(f),i-0x10)
    return '?'
for dd in sys.argv[1:]:
    out=[]
    for l in open(dd+'/log.txt',errors='ignore'):
        m=re.search(r'\[bgm\] seq (\d+) playing .* sig ([0-9a-f]{64})',l)
        if m: out.append('seq%s=%s'%(m.group(1),find(m.group(2))))
    print(os.path.basename(dd), ' '.join(out))
