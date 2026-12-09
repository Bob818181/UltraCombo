import cv2, numpy as np, json
im=cv2.imread('sfm/floor.png').astype(np.float32); cnt=np.load('sfm/floorcnt.npy')
X0,Y1,PPU=-20,26,100
b,g,r=im[...,0],im[...,1],im[...,2]
water=(g>r*0.92)&(cnt>0)&(g>25)
water=cv2.morphologyEx(water.astype(np.uint8),cv2.MORPH_OPEN,np.ones((15,15),np.uint8))
cv2.imwrite('sfm/watermask.png',water*255)
H,W=water.shape; cx,cy=0,0  # center at world (0,0)
pts=[]
for a in np.linspace(np.radians(150),np.radians(10),57):
    d=np.arange(3,30,0.02); x=cx+d*np.cos(a); y=cy+d*np.sin(a)
    i=((Y1-y)*PPU).astype(int); j=((x-X0)*PPU).astype(int); ok=(i>=0)&(i<H)&(j>=0)&(j<W)
    w=np.zeros_like(d,bool); w[ok]=water[i[ok],j[ok]]>0
    k=np.argmax(w) if w.any() else -1
    pts.append((a,d[k] if k>0 else None))
for a,d in pts: print('%5.1f %s'%(np.degrees(a),'%.2f'%d if d else '-'))
json.dump([[float(a),d] for a,d in pts],open('sfm/rad.json','w'))
