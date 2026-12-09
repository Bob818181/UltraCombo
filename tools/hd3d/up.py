import sys, torch, numpy as np
from PIL import Image
from spandrel import ModelLoader
m = ModelLoader().load_from_file(sys.argv[1]).model.eval()
img = np.asarray(Image.open(sys.argv[2]).convert('RGB')).astype(np.float32)/255
x = torch.from_numpy(img).permute(2,0,1)[None]
with torch.no_grad(): y = m(x)
out = (y[0].permute(1,2,0).clamp(0,1).numpy()*255).round().astype(np.uint8)
Image.fromarray(out).save(sys.argv[3])
