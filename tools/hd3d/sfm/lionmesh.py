import numpy as np, json, cv2, sys
sys.path.insert(0,'sfm'); from proj import proj
L=np.load('sfm/lionpts.npy'); M=np.array(json.load(open('sfm/cams.json'))['0']); R,t=M[:3,:3],M[:3,3]
poly=np.array(json.load(open('sfm/lionpoly0.json')),np.float32)
uv=proj(0,L); d=np.linalg.norm(L-t,axis=1)
# depth along camera axis
zc=-((L-t)@R)[:,2]
G=16; H,W=960,1280
gu,gv=np.meshgrid(np.arange(0,W+1,G),np.arange(0,H+1,G))
Z=np.zeros(gu.shape)
for i in range(gu.shape[0]):
    for j in range(gu.shape[1]):
        dd=np.hypot(uv[:,0]-gu[i,j],uv[:,1]-gv[i,j]); k=np.argsort(dd)[:12]
        Z[i,j]=np.percentile(zc[k],25)
Z=cv2.GaussianBlur(Z.astype(np.float32),(0,0),2.0)
mask=np.zeros((H,W),np.uint8); cv2.fillPoly(mask,[poly.astype(np.int32)],255)
mask=cv2.dilate(mask,np.ones((25,25),np.uint8))  # margin, trimmed by alpha later
f=622.5037*2; k=-0.0039225
V=[];UV=[];idx=-np.ones(gu.shape,int)
for i in range(gu.shape[0]):
    for j in range(gu.shape[1]):
        u,v=gu[i,j],gv[i,j]
        if mask[min(v,H-1),min(u,W-1)]==0: continue
        xn=(u-640)/f; yn=(v-480)/f
        for _ in range(3): r2=xn*xn+yn*yn; xn=(u-640)/f/(1+k*r2); yn=(v-480)/f/(1+k*r2)
        pc=np.array([xn,-yn,-1])*Z[i,j]; X=R@pc+t
        idx[i,j]=len(V); V.append(X.tolist()); UV.append([float(u)/W,1-float(v)/H])
Fc=[]
for i in range(gu.shape[0]-1):
    for j in range(gu.shape[1]-1):
        q=[idx[i,j],idx[i,j+1],idx[i+1,j+1],idx[i+1,j]]
        if min(q)>=0: Fc.append([int(a) for a in q])
json.dump({'V':V,'F':Fc,'UV':UV},open('sfm/lionmesh.json','w'))
cv2.imwrite('sfm/lionmask0.png',mask)
print(len(V),len(Fc),Z[mask[::G,::G][:Z.shape[0],:Z.shape[1]]>0].min() if False else '')
