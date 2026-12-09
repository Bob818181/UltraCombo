# usage: python rend.py FRAMES SAMPLES PCT OUTDIR
import bpy, json, sys, os, mathutils
S=os.path.abspath('sfm')+'/'; a=sys.argv[-4:]
bpy.ops.wm.open_mainfile(filepath=S+'stage.blend'); sc=bpy.context.scene
cams=json.load(open(S+'cams.json')); sc.cycles.samples=int(a[1]); sc.render.resolution_percentage=int(a[2])
pm=bpy.data.materials['plate'].node_tree.nodes['plate']; os.makedirs(a[3],exist_ok=True)
fr=[int(x) for x in a[0].split(',')] if a[0]!='all' else range(100)
for f in fr:
    sc.camera.matrix_world=mathutils.Matrix(cams[str(f)])
    pm.image=bpy.data.images.load(os.path.abspath('hdnomos/f%03d.png'%f),check_existing=True)
    sc.render.filepath=os.path.abspath(a[3])+'/f%03d.png'%f; bpy.ops.render.render(write_still=True)
