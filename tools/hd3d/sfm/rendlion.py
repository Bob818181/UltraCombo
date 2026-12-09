# usage: python rendlion.py FRAMES SAMPLES PCT OUTDIR TEX
import bpy, json, sys, os, mathutils, math
S=os.path.abspath('sfm')+'/'; a=sys.argv[-5:]
bpy.ops.wm.open_mainfile(filepath=S+'stage.blend'); sc=bpy.context.scene
for ob in list(sc.objects):
    if ob.type in ('MESH','LIGHT'): bpy.data.objects.remove(ob)
D=json.load(open(S+'lionmesh.json'))
me=bpy.data.meshes.new('lion'); me.from_pydata(D['V'],[],D['F']); me.update()
uvl=me.uv_layers.new()
for lp in me.loops: uvl.data[lp.index].uv=D['UV'][lp.vertex_index]
ob=bpy.data.objects.new('lion',me); sc.collection.objects.link(ob)
m=bpy.data.materials.new('lion'); m.use_nodes=True; n=m.node_tree.nodes; l=m.node_tree.links; n.remove(n['Principled BSDF'])
tc=n.new('ShaderNodeTexCoord'); im=n.new('ShaderNodeTexImage'); im.image=bpy.data.images.load(os.path.abspath(a[4])); im.interpolation='Cubic'
am=n.new('ShaderNodeTexImage'); am.image=bpy.data.images.load(S+'lionalpha.png'); am.image.colorspace_settings.name='Non-Color'
l.new(tc.outputs['UV'],im.inputs['Vector']); l.new(tc.outputs['UV'],am.inputs['Vector'])
em=n.new('ShaderNodeEmission'); l.new(im.outputs['Color'],em.inputs['Color'])
tr=n.new('ShaderNodeBsdfTransparent'); mx=n.new('ShaderNodeMixShader'); l.new(am.outputs['Color'],mx.inputs[0]); l.new(tr.outputs[0],mx.inputs[1]); l.new(em.outputs[0],mx.inputs[2])
l.new(mx.outputs[0],n['Material Output'].inputs[0]); me.materials.append(m)
# brazier holdout
prof=[(0,0.9),(0.3,0.9),(0.4,0.5),(2.2,0.5),(2.3,1.5),(2.65,1.7),(2.7,0)]
import numpy as np
V=[];F=[];N=48
for z,r in prof:
    for j in range(N): V.append((r*math.cos(2*math.pi*j/N),r*math.sin(2*math.pi*j/N),z))
for i in range(len(prof)-1):
    for j in range(N): F.append((i*N+j,i*N+(j+1)%N,(i+1)*N+(j+1)%N,(i+1)*N+j))
bm=bpy.data.meshes.new('braz'); bm.from_pydata(V,[],F); bm.update(); bo=bpy.data.objects.new('braz',bm); bo.location=(-15.2,7.9,0); sc.collection.objects.link(bo)
bo.is_holdout=True
sc.render.film_transparent=True; sc.cycles.samples=int(a[1]); sc.render.resolution_percentage=int(a[2]); sc.cycles.use_denoising=False
cams=json.load(open(S+'cams.json')); os.makedirs(a[3],exist_ok=True)
sc.render.image_settings.color_mode='RGBA'
fr=[int(x) for x in a[0].split(',')] if '-' not in a[0] else range(int(a[0].split('-')[0]),int(a[0].split('-')[1])+1)
for f in fr:
    sc.camera.matrix_world=mathutils.Matrix(cams[str(f)]); sc.render.filepath=os.path.abspath(a[3])+'/f%03d.png'%f; bpy.ops.render.render(write_still=True)
