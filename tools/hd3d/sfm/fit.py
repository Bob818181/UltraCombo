import pycolmap, numpy as np, json
r=pycolmap.Reconstruction('sfm/sparse/1')
Bm=np.load('sfm/basis.npy'); B,c0=Bm[:3],Bm[3]
P=np.array([p.xyz for p in r.points3D.values()]); Pl=(P-c0)@B.T
# floor: RANSAC on low points
rng=np.random.default_rng(0); low=Pl[Pl[:,2]<-2]; best=(0,None)
for _ in range(2000):
    s=low[rng.choice(len(low),3,replace=False)]; n=np.cross(s[1]-s[0],s[2]-s[0]); 
    if np.linalg.norm(n)<1e-6: continue
    n/=np.linalg.norm(n); d=-n.dot(s[0]); inl=np.abs(low@n+d)<0.08
    if inl.sum()>best[0]: best=(inl.sum(),n,d)
k,n,d=best; n=n if n[2]>0 else -n; d=-n.dot(low[np.abs(low@best[1]+best[2])<0.08].mean(0))
print('floor inliers',k,'normal',n,'d',d)
# new basis with exact up = n
up=n; fwd=np.array([0,1,0.]); fwd-=up*fwd.dot(up); fwd/=np.linalg.norm(fwd); right=np.cross(fwd,up)
B2=np.stack([right,fwd,up])@B  # world->new
o=c0+B.T@(up*(-d))  # point on floor below origin
Q=(P-o)@B2.T
print('floor z check',np.median(Q[np.abs(Q[:,2])<0.3,2]))
# columns: points with 0.5<z<6 histogram top view
H,xe,ye=np.histogram2d(Q[(Q[:,2]>1)&(Q[:,2]<5),0],Q[(Q[:,2]>1)&(Q[:,2]<5),1],bins=[120,100],range=[[-18,18],[0,25]])
import scipy.ndimage as nd
lab,nl=nd.label(H>6)
for i in range(1,nl+1):
    m=lab==i
    if H[m].sum()<60: continue
    xs,ys=np.nonzero(m); w=H[m]
    cx=(xe[xs]*w).sum()/w.sum()+0.15; cy=(ye[ys]*w).sum()/w.sum()+0.125
    sel=(np.hypot(Q[:,0]-cx,Q[:,1]-cy)<1.5)
    print('blob %d at x=%.2f y=%.2f pts=%d zmax=%.2f'%(i,cx,cy,H[m].sum(),np.percentile(Q[sel,2],98)))
json.dump({'B2':B2.tolist(),'o':o.tolist()},open('sfm/frame.json','w'))
