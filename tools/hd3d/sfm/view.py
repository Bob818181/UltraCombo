import pycolmap, numpy as np, matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
r=pycolmap.Reconstruction('sfm/sparse/1')
cam=list(r.cameras.values())[0]; print(cam)
P=np.array([p.xyz for p in r.points3D.values()]); C=np.array([p.color for p in r.points3D.values()])/255
ims=sorted(r.images.values(),key=lambda i:i.name)
cc=np.array([i.projection_center() for i in ims])
# fit floor plane: the up direction ~ average camera "down" vector
R=np.array([i.cam_from_world().rotation.matrix() for i in ims])
up=-R[:,1,:].mean(0); up/=np.linalg.norm(up); fwd=R[:,2,:].mean(0); fwd-=up*fwd.dot(up); fwd/=np.linalg.norm(fwd); right=np.cross(fwd,up)
B=np.stack([right,fwd,up]); Pl=(P-cc.mean(0))@B.T; Cl=(cc-cc.mean(0))@B.T
np.save('sfm/basis.npy',np.concatenate([B,cc.mean(0)[None]],0))
lo,hi=np.percentile(Pl,[2,98],0); print('extent right/fwd/up',lo,hi); print('camera path span',Cl.min(0),Cl.max(0))
fig,ax=plt.subplots(1,2,figsize=(16,8))
m=(Pl>lo-5*(hi-lo)*0.1).all(1)&(Pl<hi+(hi-lo)*0.5).all(1)
ax[0].scatter(Pl[m,0],Pl[m,1],s=1,c=C[m]); ax[0].plot(Cl[:,0],Cl[:,1],'r-'); ax[0].set_title('dall alto'); ax[0].set_aspect('equal'); ax[0].set_facecolor('k')
ax[1].scatter(Pl[m,0],Pl[m,2],s=1,c=C[m]); ax[1].plot(Cl[:,0],Cl[:,2],'r-'); ax[1].set_title('di fronte'); ax[1].set_aspect('equal'); ax[1].set_facecolor('k')
plt.savefig('sfm/top.png',dpi=80)
