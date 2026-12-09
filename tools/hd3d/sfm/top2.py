import pycolmap, numpy as np, json, matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
r=pycolmap.Reconstruction('sfm/sparse/1'); F=json.load(open('sfm/frame.json')); B2=np.array(F['B2']); o=np.array(F['o'])
P=np.array([p.xyz for p in r.points3D.values()]); C=np.array([p.color for p in r.points3D.values()])/255; Q=(P-o)@B2.T
cams=json.load(open('sfm/cams.json')); cc=np.array([np.array(cams[str(i)])[:3,3] for i in range(100)])
fig,ax=plt.subplots(1,3,figsize=(27,9))
for a,(lo,hi,t) in zip(ax,[(-1,0.25,'pavimento'),(0.25,3.6,'basso 0.25-3.6'),(3.6,12,'alto >3.6')]):
    m=(Q[:,2]>lo)&(Q[:,2]<hi)&(np.abs(Q[:,0])<22)&(Q[:,1]>-5)&(Q[:,1]<28)
    a.scatter(Q[m,0],Q[m,1],s=2,c=C[m]); a.plot(cc[:,0],cc[:,1],'r-'); a.set_aspect('equal'); a.set_facecolor('k'); a.set_title(t); a.grid(color='gray',lw=.3)
    a.set_xticks(range(-22,23,2)); a.set_yticks(range(-4,29,2))
plt.tight_layout(); plt.savefig('sfm/top2.png',dpi=60)
