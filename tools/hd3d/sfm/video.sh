set -e
S=${HD3D_WORK:-$PWD}; R=${UC:-../ultracombo}/run
cd $S && ./venv/bin/python sfm/comp.py
rm -rf $S/hd3d; mkdir -p $S/hd3d/b4a9396f; cp sfm/final/f*.png $S/hd3d/b4a9396f/
rm -rf $S/hdrun3; mkdir -p $S/hdrun3 && ln -s $S/hd3d $S/hdrun3/hd-backgrounds && cd $S/hdrun3
SEL="1900:start1:10,2000:start1:10,2100:p1right:4,2160:p1right:4,2220:p1right:4,2280:p1right:4,2340:p1hq:6,2400:start2:10,2480:p2hq:6"; W="4405:p1left:600,4405:p2left:600,5010:p1right:900,5010:p2right:900"
KI2_WAV=$S/hd3.wav KI2_DSW=fffff1ff SDL_AUDIODRIVER=dummy KI2_TRAINING=4400 ${UC:-../ultracombo}/ultracombo --data-dir $S/hdrun3/ --game ki1 --rom $R/ki-l15d.u98 --sound $R --disk $R/kinst.chd --set system.training=yes --set system.training_p2_health=last_bar --set system.training_refill=no --set video.hd_backgrounds=yes --headless 5950 --shot-every 2 --script "$SEL,$W" 2>&1 | grep -v "^frame" | tail -3
rm -rf $S/seq_hd3; mkdir $S/seq_hd3; i=0; for f in $(ls $S/hdrun3/frame_[0-9]*.ppm | sort); do n=$(basename $f .ppm | cut -c7-); [ $((10#$n)) -ge 4300 ] || continue; ln -s $f $S/seq_hd3/$(printf %05d $i).ppm; i=$((i+1)); done; echo $i
RT=29.567; OFF=$(python3 -c "print((4300-1)/59.134129)")
ffmpeg -loglevel error -y -framerate $RT -i $S/seq_cmp_o/%05d.ppm -framerate $RT -i $S/seq_hd3/%05d.ppm -ss $OFF -i $S/hd3.wav -filter_complex "[0]scale=960:720:flags=neighbor[a];[1]scale=960:720:flags=lanczos[b];[a][b]hstack=2,drawtext=text='ORIGINALE':x=10:y=690:fontsize=22:fontcolor=white:box=1:boxcolor=black@0.6,drawtext=text='FONDALE 3D (Blender)':x=970:y=690:fontsize=22:fontcolor=white:box=1:boxcolor=black@0.6,format=yuv420p[v]" -map "[v]" -map 2:a -c:v libx264 -crf 18 -c:a aac -b:a 128k -shortest -movflags +faststart $S/fondale-3d-confronto.mp4
ffprobe -v error -show_entries format=duration -of default=nw=1 $S/fondale-3d-confronto.mp4
ffmpeg -loglevel error -y -ss 20 -i $S/fondale-3d-confronto.mp4 -frames:v 1 $S/sfm/vid20.jpg
ffmpeg -loglevel error -y -ss 5 -i $S/fondale-3d-confronto.mp4 -frames:v 1 $S/sfm/vid5.jpg
