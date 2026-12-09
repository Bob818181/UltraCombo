# Build the full 3D stage. Usage: python build.py  -> sfm/stage.blend
import bpy, json, math, numpy as np, mathutils
S='sfm/'; cols=json.load(open(S+'cols.json'))
bpy.ops.wm.read_factory_settings(use_empty=True); sc=bpy.context.scene
def N(m): return m.node_tree.nodes, m.node_tree.links
def lathe(name,prof,n=96,loc=(0,0,0)):
    prof=np.array(prof,float); V=[];F=[]
    for z,r in prof:
        for j in range(n):
            a=2*math.pi*j/n; V.append((r*math.cos(a),r*math.sin(a),z))
    for i in range(len(prof)-1):
        for j in range(n):
            a=i*n+j; b=i*n+(j+1)%n; F.append((a,b,b+n,a+n))
    V.append((0,0,prof[0,0])); F+= [(len(V)-1,(j+1)%n,j) for j in range(n)]
    me=bpy.data.meshes.new(name); me.from_pydata(V,[],F); me.update()
    for p in me.polygons: p.use_smooth=True
    ob=bpy.data.objects.new(name,me); ob.location=loc; sc.collection.objects.link(ob); return ob
# ---- materials
def gold_mat():
    m=bpy.data.materials.new('gold'); m.use_nodes=True; n,l=N(m); b=n['Principled BSDF']
    tc=n.new('ShaderNodeTexCoord'); no=n.new('ShaderNodeTexNoise'); no.inputs['Scale'].default_value=1.1; no.inputs['Detail'].default_value=8; no.inputs['Distortion'].default_value=0.5; no.inputs['Roughness'].default_value=0.55
    vo=n.new('ShaderNodeTexVoronoi'); vo.feature='SMOOTH_F1'; vo.inputs['Scale'].default_value=2.2; vo.inputs['Smoothness'].default_value=0.25
    l.new(tc.outputs['Object'],no.inputs['Vector']); l.new(no.outputs['Color'],vo.inputs['Vector'])
    mx=n.new('ShaderNodeMath'); mx.operation='MULTIPLY_ADD'; mx.inputs[1].default_value=1.0
    l.new(vo.outputs['Distance'],mx.inputs[0]); l.new(no.outputs['Fac'],mx.inputs[2])
    bu=n.new('ShaderNodeBump'); bu.inputs['Strength'].default_value=0.8; bu.inputs['Distance'].default_value=0.06
    l.new(mx.outputs[0],bu.inputs['Height']); l.new(bu.outputs['Normal'],b.inputs['Normal'])
    ao=n.new('ShaderNodeAmbientOcclusion'); ao.inputs['Distance'].default_value=0.15
    cr=n.new('ShaderNodeValToRGB'); cr.color_ramp.elements[0].color=(0.38,0.17,0.02,1); cr.color_ramp.elements[1].color=(0.95,0.52,0.12,1)
    l.new(ao.outputs['AO'],cr.inputs['Fac'])
    n2=n.new('ShaderNodeTexNoise'); n2.inputs['Scale'].default_value=2.8; n2.inputs['Detail'].default_value=6; n2.inputs['Roughness'].default_value=0.65; l.new(tc.outputs['Object'],n2.inputs['Vector'])
    c2=n.new('ShaderNodeValToRGB'); c2.color_ramp.elements[0].position=0.6; c2.color_ramp.elements[1].position=0.7; c2.color_ramp.elements[0].color=(0.4,0.27,0.08,1); c2.color_ramp.elements[1].color=(1,1,1,1)
    l.new(n2.outputs['Fac'],c2.inputs['Fac'])
    mu=n.new('ShaderNodeMix'); mu.data_type='RGBA'; mu.blend_type='MULTIPLY'; mu.inputs['Factor'].default_value=1.0
    l.new(cr.outputs['Color'],mu.inputs[6]); l.new(c2.outputs['Color'],mu.inputs[7]); l.new(mu.outputs[2],b.inputs['Base Color'])
    h2=n.new('ShaderNodeMath'); h2.operation='MULTIPLY_ADD'; h2.inputs[1].default_value=-0.5; l.new(c2.outputs['Color'],h2.inputs[0]); l.new(mx.outputs[0],h2.inputs[2])
    l.new(h2.outputs[0],bu.inputs['Height'])
    rr=n.new('ShaderNodeMapRange'); rr.inputs[3].default_value=0.3; rr.inputs[4].default_value=0.55
    l.new(no.outputs['Fac'],rr.inputs[0]); l.new(rr.outputs[0],b.inputs['Roughness'])
    b.inputs['Metallic'].default_value=1; return m
gold=gold_mat()
def plate_mat(name,strength=1.0):
    # camera-projected original frame (upscaled): looks exactly like the plate from the camera
    m=bpy.data.materials.new(name); m.use_nodes=True; n,l=N(m); n.remove(n['Principled BSDF'])
    tc=n.new('ShaderNodeTexCoord'); im=n.new('ShaderNodeTexImage'); im.name='plate'; im.extension='EXTEND'; im.interpolation='Cubic'
    em=n.new('ShaderNodeEmission'); em.inputs['Strength'].default_value=strength
    l.new(tc.outputs['Window'],im.inputs['Vector']); l.new(im.outputs['Color'],em.inputs['Color']); l.new(em.outputs[0],n['Material Output'].inputs[0]); return m
plate=plate_mat('plate')
def floor_mat():
    m=bpy.data.materials.new('floor'); m.use_nodes=True; n,l=N(m); b=n['Principled BSDF']
    tc=n.new('ShaderNodeTexCoord'); mp=n.new('ShaderNodeMapping')
    # floor.png covers x -20..18, y -3..26
    mp.inputs['Location'].default_value=(20/38,3/29,0); mp.inputs['Scale'].default_value=(1/38,1/29,1)
    im=n.new('ShaderNodeTexImage'); im.image=bpy.data.images.load(__import__('os').path.abspath(S+'floor.png')); im.interpolation='Cubic'; im.extension='EXTEND'
    l.new(tc.outputs['Object'],mp.inputs['Vector']); l.new(mp.outputs[0],im.inputs['Vector'])
    em=n.new('ShaderNodeEmission'); em.inputs['Strength'].default_value=1.08; l.new(im.outputs['Color'],em.inputs['Color'])
    gl=n.new('ShaderNodeBsdfGlossy'); gl.inputs['Roughness'].default_value=0.04; gl.inputs['Color'].default_value=(1,1,1,1)
    fr=n.new('ShaderNodeFresnel'); fr.inputs['IOR'].default_value=1.55
    fm=n.new('ShaderNodeMath'); fm.operation='MULTIPLY'; fm.inputs[1].default_value=0.25; l.new(fr.outputs[0],fm.inputs[0]); mx=n.new('ShaderNodeMixShader'); l.new(fm.outputs[0],mx.inputs[0]); l.new(em.outputs[0],mx.inputs[1]); l.new(gl.outputs[0],mx.inputs[2])
    l.new(mx.outputs[0],n['Material Output'].inputs[0]); n.remove(b); return m
def water_mat():
    m=bpy.data.materials.new('water'); m.use_nodes=True; n,l=N(m); b=n['Principled BSDF']
    b.inputs['Base Color'].default_value=(0.06,0.09,0.05,1); b.inputs['Roughness'].default_value=0.12; b.inputs['IOR'].default_value=1.33
    tc=n.new('ShaderNodeTexCoord'); mp=n.new('ShaderNodeMapping'); mp.inputs['Scale'].default_value=(0.5,1.6,1)
    no=n.new('ShaderNodeTexNoise'); no.inputs['Scale'].default_value=2.5; no.inputs['Detail'].default_value=10; no.inputs['Roughness'].default_value=0.6
    l.new(tc.outputs['Object'],mp.inputs['Vector']); l.new(mp.outputs[0],no.inputs['Vector'])
    bu=n.new('ShaderNodeBump'); bu.inputs['Strength'].default_value=1.0; bu.inputs['Distance'].default_value=0.6; l.new(no.outputs['Fac'],bu.inputs['Height']); l.new(bu.outputs['Normal'],b.inputs['Normal'])
    return m
def add(ob,m): ob.data.materials.append(m); return ob
floor=floor_mat(); water=water_mat()
# ---- geometry
fl=json.load(open(S+'floorpoly.json'))  # floor outline [[x,y],...]
me=bpy.data.meshes.new('floor'); me.from_pydata([(x,y,0) for x,y in fl],[],[list(range(len(fl)))]); me.update()
ob=bpy.data.objects.new('floor',me); sc.collection.objects.link(ob); add(ob,floor)
# slab edge
V=[(x,y,0) for x,y in fl]+[(x,y,-0.5) for x,y in fl]; n=len(fl)
me=bpy.data.meshes.new('edge'); me.from_pydata(V,[],[(i,(i+1)%n,(i+1)%n+n,i+n) for i in range(n)]); me.update()
ob=bpy.data.objects.new('edge',me); sc.collection.objects.link(ob); add(ob,gold)
bpy.ops.mesh.primitive_circle_add(radius=85,vertices=256,fill_type='NGON',location=(0,0,-0.35)); add(bpy.context.object,water); bpy.context.object.name='water'
colprof=[(0,1.12),(0.06,1.15),(0.12,1.12),(0.16,1.07),(1.88,1.06),(1.92,1.01),(1.96,1.07),(2.1,1.08),(2.13,1.0),(2.18,1.07),(2.25,1.07),(2.4,1.06),(2.5,1.02),(2.56,0.95),(14,0.95)]
lprof=[(0,0.82),(0.08,0.88),(0.2,0.86),(0.3,0.78),(0.36,0.6),(0.4,0.46),(0.46,0.44),(0.5,0.40),(0.9,0.40),(0.93,0.44),(0.98,0.44),(1.0,0.40),(1.38,0.40),(1.4,0.6),(1.45,0.66),(1.58,0.64),(1.62,0.42),(1.98,0.42),(2.0,0.7),(2.05,0.74),(2.2,0.74),(2.22,0.7),(2.26,0.76),(2.45,0.78),(2.6,0.72),(2.72,0.58),(2.8,0.4),(2.84,0.28),(2.88,0.26),(2.92,0.3),(3.0,0.28),(3.1,0.2),(3.2,0.12),(3.35,0.05),(3.42,0.0)]
ex=json.load(open(S+'extra.json'))
for i,(x,y,R) in enumerate(ex['columns']):
    add(lathe('col%d'%i,[(z,r*R) for z,r in colprof],128,(x,y,0)),gold)
for i,(x,y) in enumerate(ex['lanterns']):
    add(lathe('lan%d'%i,[(z,r*1.17) for z,r in lprof],96,(x,y,0)),gold)
# proxies shown with the camera-projected plate (lion wall, banners, poles)
for i,poly in enumerate(ex['proxies']):
    pts=poly['xy']; h=poly['h']; n=len(pts)
    V=[(x,y,-0.01) for x,y in pts]+[(x,y,h) for x,y in pts]
    F=[(j,(j+1)%n,(j+1)%n+n,j+n) for j in range(n)]+[list(range(n))[::-1],list(range(n,2*n))]
    me=bpy.data.meshes.new('px%d'%i); me.from_pydata(V,[],F); me.update(); ob=bpy.data.objects.new('px%d'%i,me); sc.collection.objects.link(ob); add(ob,plate)
# ---- world & lights
w=bpy.data.worlds.new('w'); sc.world=w; w.use_nodes=True; n,l=N(w)
tc=n.new('ShaderNodeTexCoord'); sep=n.new('ShaderNodeSeparateXYZ'); l.new(tc.outputs['Generated'],sep.inputs[0])
cr=n.new('ShaderNodeValToRGB'); e=cr.color_ramp.elements; e[0].position=0.0; e[0].color=(0,0,0,1); e[1].position=0.1; e[1].color=(0,0,0,1)
l.new(sep.outputs['Z'],cr.inputs[0]); l.new(cr.outputs[0],n['Background'].inputs[0])
for L in ex['lights']:
    bpy.ops.object.light_add(type=L['type'],location=L['loc']); o=bpy.context.object; d=o.data; d.energy=L['e']; d.color=L['col']
    if L['type']=='AREA': d.size=L.get('size',4)
    if 'aim' in L:
        v=mathutils.Vector(L['aim'])-o.location; o.rotation_euler=v.to_track_quat('-Z','Y').to_euler()
bpy.ops.object.camera_add(); cam=bpy.context.object; sc.camera=cam; cam.data.lens=35.0*622.5037/640/(35/36)*35/35 if False else 622.5037/640*36; cam.data.sensor_width=36; cam.data.sensor_fit='HORIZONTAL'; cam.data.clip_end=500
sc.render.engine='CYCLES'; sc.cycles.device='CPU'; sc.cycles.use_denoising=True
sc.render.resolution_x=1280; sc.render.resolution_y=960
sc.view_settings.view_transform='Standard'
bpy.ops.wm.save_as_mainfile(filepath=__import__('os').path.abspath(S+'stage.blend'))
# the far "moon" light must not appear as a big mirror patch
for ob in bpy.data.objects:
    if ob.type=='LIGHT' and ob.location.y>60: ob.visible_glossy=False
mw=bpy.data.materials['water']; nn=mw.node_tree.nodes; bb=nn['Principled BSDF']; bb.inputs['Emission Color'].default_value=(0.04,0.07,0.035,1); bb.inputs['Emission Strength'].default_value=0.3
bpy.ops.wm.save_as_mainfile(filepath=__import__('os').path.abspath(S+'stage.blend'))
