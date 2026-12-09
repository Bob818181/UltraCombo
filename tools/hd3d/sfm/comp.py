from PIL import Image; import os
os.makedirs('sfm/final',exist_ok=True)
for f in range(100):
    a=Image.open('sfm/full/f%03d.png'%f).convert('RGB'); b=Image.open('sfm/lionall/f%03d.png'%f)
    a.paste(b,(0,0),b); a.save('sfm/final/f%03d.png'%f)
print('ok')
