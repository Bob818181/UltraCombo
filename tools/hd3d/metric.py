import sys,numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter
K=[0,14,28,42,56,71,85,99]
def err(d,n):
    a=np.asarray(Image.open(f'{d}/f{n:03d}.png').convert('RGB').resize((320,240),Image.BOX)).astype(float)
    b=np.asarray(Image.open(f'dec/f{n:03d}.png').convert('RGB')).astype(float)
    hp=lambda x:x-gaussian_filter(x,(6,6,0))
    return np.abs(a-b).mean(), np.abs(hp(a)-hp(b)).mean(), (np.abs(hp(a)-hp(b)).mean(-1)>20).mean()*100
for d in sys.argv[1:]:
    k=np.array([err(d,n) for n in K]); m=np.array([err(d,n) for n in range(100) if n not in K])
    print(f"{d:10s} keyframes: diff {k[:,0].mean():5.1f} detail {k[:,1].mean():5.1f} bad% {k[:,2].mean():5.1f} | intermediate: diff {m[:,0].mean():5.1f} detail {m[:,1].mean():5.1f} bad% {m[:,2].mean():5.1f}  worst bad% {m[:,2].max():.1f}")
