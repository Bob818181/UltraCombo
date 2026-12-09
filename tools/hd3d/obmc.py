# overlapped block copy: each game block is copied with a margin and a smooth window,
# so neighbouring blocks with different sources crossfade instead of making a hard seam
import sys,os,json,numpy as np
from PIL import Image
KD,OUT=sys.argv[1],sys.argv[2]; os.makedirs(OUT,exist_ok=True)
only=[int(a) for a in sys.argv[3:]] or range(100)
K=[0,14,28,42,56,71,85,99]; B=16; MG=int(os.environ.get('MG','8'))
M=json.load(open('blockmap.json'))
HD=np.stack([np.asarray(Image.open(f'{KD}/f{k:03d}.png').convert('RGB')).astype(np.float32) for k in K])
P=np.pad(HD,((0,0),(MG,MG+B),(MG,MG+B),(0,0)),mode='edge')
L=B+2*MG; r=np.arange(L)+0.5
w1=np.clip(np.minimum(r,L-r)/(2*MG),0,1) if MG else np.ones(L); w1=np.sin(w1*np.pi/2)**2
W=np.outer(w1,w1)[...,None]
for n in only:
    v=M[str(n)]
    if 'key' in v: out=HD[v['key']]
    else:
        acc=np.zeros((960+2*MG,1280+2*MG,3),np.float32); ws=np.zeros((960+2*MG,1280+2*MG,1),np.float32)
        for b,(f,y,x) in enumerate(v['src']):
            by,bx=divmod(b,80)
            acc[by*B:by*B+L,bx*B:bx*B+L]+=P[f,y*4:y*4+L,x*4:x*4+L]*W; ws[by*B:by*B+L,bx*B:bx*B+L]+=W
        out=(acc/np.maximum(ws,1e-6))[MG:MG+960,MG:MG+1280]
    Image.fromarray(np.clip(out,0,255).astype(np.uint8)).save(f'{OUT}/f{n:03d}.png',compress_level=1)
