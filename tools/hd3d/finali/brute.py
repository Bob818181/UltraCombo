import subprocess, sys, os, json, itertools
from concurrent.futures import ThreadPoolExecutor
import numpy as np
D=os.path.dirname(os.path.abspath(__file__))
DIR={'F':['p1right'],'B':['p1left'],'D':['p1down'],'U':['p1up'],'DF':['p1down','p1right'],'DB':['p1down','p1left'],'UF':['p1up','p1right'],'UB':['p1up','p1left'],'N':[]}
BTN={'QP':'p1hq','MP':'p1hm','FP':'p1hf','QK':'p1lq','MK':'p1lm','FK':'p1lf'}
def mk(seq,btn,start,step=4,pre=''):
    ev=[]; f=start
    if pre=='back': ev.append('%d:p1left:40'%f); f+=44
    if pre=='far': ev.append('%d:p1left:90'%f); f+=94
    if pre.startswith('b') and pre[1:].isdigit(): n=int(pre[1:]); ev.append('%d:p1left:%d'%(f,n)); f+=n+4
    if pre=='near': ev.append('%d:p1right:30'%f); f+=34
    for i,d in enumerate(seq):
        last=i==len(seq)-1
        for k in DIR[d]: ev.append('%d:%s:%d'%(f,k,step+(3 if last else 0)))
        if not last: f+=step
    ev.append('%d:%s:5'%(f+1,BTN[btn]))
    return ','.join(ev)
def readppm(p):
    with open(p,'rb') as fh:
        d=fh.read()
    # P6 w h 255
    parts=d.split(b'\n',3)
    w,h=map(int,parts[1].split()); return np.frombuffer(parts[3],np.uint8)[:w*h*3].reshape(h,w,3)
def run(name,script,state,end=int(os.environ.get("END","5600"))):
    o=os.path.join(D,'bf',name)
    subprocess.run(['bash',os.path.join(D,'run.sh'),o,str(end),'10',script,'--load',state],capture_output=True)
    vict=None
    for f in range(4600,end+1,10):
        p=os.path.join(o,'frame_%05d.ppm'%f)
        if not os.path.exists(p): continue
        a=readppm(p)
        if a.mean()<12 and vict is None: vict=f
    # cleanup frames except sparse ones
    for fn in os.listdir(o):
        if fn.startswith('frame_') and fn.endswith('.ppm'):
            n=fn[6:11]
            if not n.isdigit() or int(n)%40: os.remove(os.path.join(o,fn))
    return vict
if __name__=='__main__':
    cands=json.load(open(sys.argv[1])); state=sys.argv[2]; out=sys.argv[3]
    def job(c):
        name,script=c
        v=run(name,script,state); return name,v
    res={}
    with ThreadPoolExecutor(4) as ex:
        for name,v in ex.map(job,cands):
            res[name]=v; print(name,v,flush=True)
    json.dump(res,open(out,'w'))
