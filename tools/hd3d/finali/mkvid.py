import os,subprocess,numpy as np
from PIL import Image
segs=[('s1','1 - ULTRA COMBO','Combo: indietro tenuto, avanti + PM  ->  calcio  ->  indietro tenuto, avanti + PM'),
('s2','2 - HUMILIATION (Umiliazione)','Fine incontro, avversario stordito: mezzo cerchio indietro + Pugno Forte'),
('s3','3 - NO MERCY: INFARTO','Media distanza: indietro, avanti, avanti + Pugno Veloce'),
('s4','4 - NO MERCY: RANA + PESTONE','Da vicino: giu, avanti, indietro + Calcio Veloce  ->  Calcio Forte per il pestone')]
F='/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'
parts=[]
for s,t,sub in segs:
    fr=sorted(int(f[6:11]) for f in os.listdir(s) if f.startswith('frame_') and f[6:11].isdigit())
    v=None
    for f in fr:
        if f>4650 and np.asarray(Image.open('%s/frame_%05d.ppm'%(s,f)).resize((64,48))).mean()<12: v=f;break
    end=min(v+200 if v else 5300, fr[-1])
    d=os.path.join(s,'seq'); os.makedirs(d,exist_ok=True)
    for fn in os.listdir(d): os.remove(os.path.join(d,fn))
    i=0
    for f in fr:
        if 4422<=f<=end: os.symlink(os.path.abspath('%s/frame_%05d.ppm'%(s,f)),'%s/%05d.ppm'%(d,i)); i+=1
    dur=i/29.567
    out='part_%s.mp4'%s; parts.append(out)
    def esc(x): return x.replace(':','\\:').replace("'","\u2019")
    vf=("scale=1280:960:flags=lanczos,drawtext=fontfile=%s:text='%s':x=(w-tw)/2:y=115:fontsize=60:fontcolor=white:borderw=3:bordercolor=black,"
        "drawtext=fontfile=%s:text='%s':x=(w-tw)/2:y=h-70:fontsize=26:fontcolor=white:box=1:boxcolor=black@0.6:boxborderw=12,format=yuv420p")%(F,esc(t),F,esc(sub))
    subprocess.run(['ffmpeg','-loglevel','error','-y','-framerate','29.567','-i',d+'/%05d.ppm','-ss','0.372','-t','%.3f'%dur,'-i',s+'/a.wav',
      '-vf',vf,'-c:v','libx264','-crf','16','-preset','slow','-r','29.567','-c:a','aac','-b:a','160k','-ar','48000','-shortest',out],check=True)
    print(s,v,end,i,dur)
open('parts.txt','w').write(''.join("file '%s'\n"%os.path.abspath(p) for p in parts))
subprocess.run(['ffmpeg','-loglevel','error','-y','-f','concat','-safe','0','-i','parts.txt','-c','copy','-movflags','+faststart','orchid-mosse-finali-3d.mp4'],check=True)
