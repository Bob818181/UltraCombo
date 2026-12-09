# leggera correzione (CLAHE + nitidezza) delle 8 chiavi ingrandite con Nomos2
import cv2, numpy as np
for k in (0,14,28,42,56,71,85,99):
    im=cv2.imread(f'keynomos/raw{k:03d}.png')
    lab=cv2.cvtColor(im,cv2.COLOR_BGR2LAB)
    cl=cv2.createCLAHE(clipLimit=1.6,tileGridSize=(8,8)).apply(lab[...,0])
    lab[...,0]=cv2.addWeighted(lab[...,0],0.5,cl,0.5,0)
    im=cv2.cvtColor(lab,cv2.COLOR_LAB2BGR).astype(np.float32)
    bl=cv2.GaussianBlur(im,(0,0),2)
    im=np.clip(im+0.6*(im-bl),0,255)
    cv2.imwrite(f'keynomos/f{k:03d}.png',im.astype(np.uint8))
