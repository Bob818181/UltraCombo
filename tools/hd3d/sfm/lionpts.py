import pycolmap, numpy as np, json, cv2, sys
sys.path.insert(0,'sfm'); from proj import proj
r=pycolmap.Reconstruction('sfm/sparse/1'); F=json.load(open('sfm/frame.json')); B2=np.array(F['B2']); o=np.array(F['o'])
poly=np.array([(195,140),(300,75),(390,40),(470,40),(560,85),(600,150),(625,200),(628,260),(590,300),(575,345),(520,420),(460,445),(400,430),(300,410),(250,380),(215,290),(200,220)],np.float32)*4/3
json.dump(poly.tolist(),open('sfm/lionpoly0.json','w'))
P=np.array([p.xyz for p in r.points3D.values()]); Q=(P-o)@B2.T
uv=proj(0,Q); inside=np.array([cv2.pointPolygonTest(poly,(float(u),float(v)),False)>=0 for u,v in uv])
im0=[i for i in r.images.values() if i.name.startswith('f000')][0]
seen=set(p.point3D_id for p in im0.points2D if p.has_point3D()); keys=list(r.points3D.keys())
vis=np.array([k in seen for k in keys])
L=Q[inside&vis]; print(len(L)); print('x',np.percentile(L[:,0],[2,50,98]),'y',np.percentile(L[:,1],[2,50,98]),'z',np.percentile(L[:,2],[2,50,98]))
np.save('sfm/lionpts.npy',L)
cams=json.load(open('sfm/cams.json')); t=np.array(cams['0'])[:3,3]; print('dist',np.percentile(np.linalg.norm(L-t,axis=1),[2,50,98]))
