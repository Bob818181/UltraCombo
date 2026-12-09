import struct, sys, numpy as np
from PIL import Image
import os; S=os.environ.get('HD3D_WORK',os.getcwd())
d=open(sys.argv[1],'rb').read(); out=sys.argv[2]
D=0x5b1000+0x3724e00; F=153600
offs=struct.unpack_from('<122I',d,D)
KB=D+offs[0]
allpix=np.frombuffer(d,dtype='<u2',count=(F*12)//2,offset=KB)  # keyframes + following
def frame(n):
    i=n+2; a=D+4*i+offs[i]; fl,kf=struct.unpack_from('<hh',d,a)
    base=kf*76800
    if fl<0: return allpix[base:base+76800].reshape(240,320).copy(), kf, None
    words=struct.unpack_from('<2701I',d,a+4)
    bits=''.join(f'{w:032b}' for w in words)
    img=np.zeros((240,320),np.uint16); src=allpix
    idxs=[]
    for b in range(4800):
        idx=int(bits[b*18:b*18+18],2); idxs.append(idx)
        by,bx=divmod(b,80)
        for r in range(4):
            s=base+idx+r*320
            img[by*4+r,bx*4:bx*4+4]=src[s:s+4]
    return img,kf,idxs
def rgb(px):
    r=(px&31);g=(px>>5)&31;b=(px>>10)&31
    a=np.stack([r,g,b],-1).astype(np.uint8); return (a<<3)|(a>>2)
if __name__=='__main__':
    for n in range(100):
        img,kf,_=frame(n)
        Image.fromarray(rgb(img)).save(f'{out}/f{n:03d}.png')
