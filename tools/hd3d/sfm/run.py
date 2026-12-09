import pycolmap, pathlib
p=pathlib.Path('sfm'); db=p/'db.db'
if db.exists(): db.unlink()
eo=pycolmap.FeatureExtractionOptions(); eo.sift.max_num_features=8000
ro=pycolmap.ImageReaderOptions(); ro.camera_model='SIMPLE_RADIAL'
pycolmap.extract_features(db,p/'img',camera_mode=pycolmap.CameraMode.SINGLE,reader_options=ro,extraction_options=eo)
mo=pycolmap.SequentialPairingOptions(); mo.overlap=15
pycolmap.match_sequential(db,pairing_options=mo)
out=p/'sparse'; out.mkdir(exist_ok=True)
recs=pycolmap.incremental_mapping(db,p/'img',out)
for i,r in recs.items(): print(i,r.summary())
