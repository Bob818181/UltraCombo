import pycolmap, numpy as np, json
r=pycolmap.Reconstruction('sfm/sparse/1'); F=json.load(open('sfm/frame.json')); B2=np.array(F['B2']); o=np.array(F['o'])
cams={}
for im in r.images.values():
    Rw=im.cam_from_world().rotation.matrix(); C=im.projection_center()
    # camera axes in world: rows of Rw (x right,y down,z fwd)
    Rn=Rw@B2.T  # new-world -> cam
    M=np.eye(4); bl=np.diag([1,-1,-1])@Rn  # blender cam axes
    M[:3,:3]=bl.T; M[:3,3]=B2@(C-o)
    cams[int(im.name[1:4])]=M.tolist()
json.dump(cams,open('sfm/cams.json','w'))
print(len(cams), np.array(cams[0])[:3,3], np.array(cams[99])[:3,3])
