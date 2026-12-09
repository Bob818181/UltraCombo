import numpy as np, json
cams=json.load(open('sfm/cams.json'))
f=622.5037*2; k=-0.0039225
def proj(fr,X):
    M=np.array(cams[str(fr)]); R,t=M[:3,:3],M[:3,3]; P=(np.asarray(X,float)-t)@R
    z=-P[...,2]; xn=P[...,0]/z; yn=-P[...,1]/z; r2=xn*xn+yn*yn
    return np.stack([f*xn*(1+k*r2)+640,f*yn*(1+k*r2)+480],-1)
