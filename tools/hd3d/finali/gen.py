import json,sys
sys.path.insert(0,'.')
from brute import mk
M={'qcf':'D DF F','qcb':'D DB B','dp':'F D DF','rdp':'B D DB','hcf':'B DB D DF F','hcb':'F DF D DB B','hcbf':'F DF D DB B F','hcfb':'B DB D DF F B',
'bf':'B F','fb':'F B','fbf':'F B F','bfb':'B F B','fbfb':'F B F B','bfbf':'B F B F','bbf':'B B F','ffb':'F F B','dd':'D D','du':'D U','fff':'F F F','bbb':'B B B','dbf':'D B F','dfb':'D F B'}
pre=sys.argv[1] if len(sys.argv)>1 else ''
c=[]
for m,s in M.items():
    for b in ['QP','MP','FP','QK','MK','FK']:
        c.append(('%s_%s_%s'%(pre or 'close',m,b), mk(s.split(),b,4560,pre=pre)))
json.dump(c,open('cands_%s.json'%(pre or 'close'),'w')); print(len(c))
