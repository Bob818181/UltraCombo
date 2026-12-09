import cv2, numpy as np, json
im=cv2.imread('sfm/floor.png').astype(np.float32); cnt=np.load('sfm/floorcnt.npy')
m=(cnt>=2).astype(np.float32)
# pull-push hole filling
def pp(img,m):
    if min(m.shape)<4: 
        w=m.sum(); return np.ones_like(img)*(img*m[...,None]).sum((0,1))/max(w,1e-6)
    s=cv2.resize(img*m[...,None],(img.shape[1]//2,img.shape[0]//2),interpolation=cv2.INTER_AREA); sm=cv2.resize(m,(m.shape[1]//2,m.shape[0]//2),interpolation=cv2.INTER_AREA)
    low=pp(s/np.maximum(sm,1e-6)[...,None],(sm>0.01).astype(np.float32))
    up=cv2.resize(low,(img.shape[1],img.shape[0]),interpolation=cv2.INTER_LINEAR)
    return img*m[...,None]+up*(1-m[...,None])
out=pp(im,m); cv2.imwrite('sfm/floor.png',np.clip(out,0,255).astype(np.uint8))
p0=np.array([-7.43,20.65]); d=np.array([23.76,-15.1]); d/=np.linalg.norm(d); n=np.array([d[1],-d[0]])
poly=[p0+t*d+s*n for t,s in [(-30,-7.8),(50,-7.8),(50,35),(-30,35)]]
json.dump([list(map(float,p)) for p in poly],open('sfm/floorpoly.json','w')); print(poly)
