import pycolmap, numpy as np, json
r=pycolmap.Reconstruction('sfm/sparse/1'); F=json.load(open('sfm/frame.json')); B2=np.array(F['B2']); o=np.array(F['o'])
P=np.array([p.xyz for p in r.points3D.values()]); Q=(P-o)@B2.T
out=[]
for cx,cy in [(-1.15,16),(5.28,11.77),(8.3,9.76),(12.17,7.99),(1.74,14.56),(-7.14,20.6),(-9.88,9.6)]:
    for it in range(5):
        s=Q[(np.hypot(Q[:,0]-cx,Q[:,1]-cy)<1.6)&(Q[:,2]>0.3)&(Q[:,2]<5)]
        A=np.c_[2*s[:,0],2*s[:,1],np.ones(len(s))]; b=(s[:,:2]**2).sum(1)
        x=np.linalg.lstsq(A,b,rcond=None)[0]; R=np.sqrt(x[2]+x[0]**2+x[1]**2)
        if R>2.5: break
        cx,cy=x[0],x[1]
    zs=Q[(np.hypot(Q[:,0]-cx,Q[:,1]-cy)<R+0.3),2]
    print('%.2f %.2f R=%.2f n=%d z98=%.2f'%(cx,cy,R,len(s),np.percentile(zs,98)))
    out.append([cx,cy,R])
json.dump(out,open('sfm/cols.json','w'))
