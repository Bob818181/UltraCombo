import numpy as np, json, cv2
cams=json.load(open('sfm/cams.json')); cols=json.load(open('sfm/cols.json'))
f=622.5037*2; cx,cy=640,480; k=-0.0039225
X0,X1,Y0,Y1,PPU=-20,18,-3,26,100
W,H=(X1-X0)*PPU,(Y1-Y0)*PPU
frames=[cv2.imread('hdnomos/f%03d.png'%i) for i in range(100)]
Ms=[np.array(cams[str(i)]) for i in range(100)]
occ=[(c[0],c[1],c[2]*0.95,12 if c[2]>0.9 else 3.3) for c in cols]
out=np.zeros((H,W,3),np.uint8); cnt=np.zeros((H,W),np.uint16)
S=100
for r0 in range(0,H,S):
    ys=Y1-(np.arange(r0,r0+S)+.5)/PPU; xs=X0+(np.arange(W)+.5)/PPU
    gx,gy=np.meshgrid(xs,ys); stack=np.zeros((100,S,W,3),np.uint8); val=np.zeros((100,S,W),bool)
    for i,M in enumerate(Ms):
        R,t=M[:3,:3],M[:3,3]
        P=np.stack([gx-t[0],gy-t[1],-t[2]*np.ones_like(gx)],-1)@R
        z=-P[...,2]; xn=P[...,0]/z; yn=-P[...,1]/z; r2=xn*xn+yn*yn
        u=(f*xn*(1+k*r2)+cx).astype(np.float32); v=(f*yn*(1+k*r2)+cy).astype(np.float32)
        ok=(z>0.5)&(u>2)&(u<1277)&(v>2)&(v<957)
        # grazing angle limit: skip far samples (distance>25)
        d=np.hypot(gx-t[0],gy-t[1]); ok&=d<22
        for (ox,oy,orr,oh) in occ:
            dx,dy=gx-t[0],gy-t[1]; L2=dx*dx+dy*dy
            s=((ox-t[0])*dx+(oy-t[1])*dy)/L2; s=np.clip(s,0,1)
            hit=(np.hypot(t[0]+s*dx-ox,t[1]+s*dy-oy)<orr)&(s<0.999)
            zr=t[2]*(1-s); ok&=~(hit&(zr<oh))
        stack[i]=cv2.remap(frames[i],u,v,cv2.INTER_CUBIC); val[i]=ok
    n=val.sum(0); s=stack.astype(np.float32); s[~val]=np.nan
    med=np.nanmedian(s,0); med=np.nan_to_num(med)
    out[r0:r0+S]=np.clip(med,0,255).astype(np.uint8); cnt[r0:r0+S]=n
    print(r0,flush=True)
cv2.imwrite('sfm/floor.png',out); np.save('sfm/floorcnt.npy',cnt)
cv2.imwrite('sfm/floor_small.png',cv2.resize(out,(W//4,H//4),interpolation=cv2.INTER_AREA))
