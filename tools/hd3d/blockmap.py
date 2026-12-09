# exact block sources of every camera position, from the game's own data
import sys,json,numpy as np
sys.argv=['x','disk/kinst.raw','/dev/null']
exec(open('decode.py').read().split("if __name__")[0])
M={}
for n in range(100):
    img,kf,idxs=frame(n)
    if idxs is None: M[n]={'key':kf}; continue
    src=[]
    for idx in idxs:
        p=kf*76800+idx; f=p//76800; y,x=divmod(p%76800,320); src.append([f,y,x])
    M[n]={'kf':kf,'src':src}
    # verify
json.dump(M,open('blockmap.json','w'))
keys=sorted(set(v.get('key',-1) for v in M.values())); print('keyframes at',[n for n in M if 'key' in M[n]],[M[n]['key'] for n in M if 'key' in M[n]])
import collections
print(collections.Counter(s[0] for n in M if 'src' in M[n] for s in M[n]['src']))
