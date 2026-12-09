import sys; sys.path.insert(0,'sfm'); from proj import proj; import cv2, numpy as np, json
cols=json.load(open('sfm/cols.json'))
for fr,ci in [(42,0),(99,1)]:
    x,y,R=cols[ci]; im=cv2.imread('hdnomos/f%03d.png'%fr)
    for z in np.arange(0,4.01,0.25):
        u,v=proj(fr,[x,y,z]); cv2.line(im,(int(u)-150,int(v)),(int(u)-110,int(v)),(0,255,0) if z%1==0 else (0,120,0),1)
        cv2.putText(im,'%.2f'%z,(int(u)-200,int(v)+4),0,0.4,(0,255,0),1)
        ur,_=proj(fr,[x+R,y,z]); cv2.circle(im,(int(ur),int(v)),2,(255,0,255),-1)
    u,v=proj(fr,[x,y,1.0]); u,v=int(u),int(v)
    cv2.imwrite('sfm/lant%d.png'%ci,im[max(0,v-200):v+300,max(0,u-300):u+300])
