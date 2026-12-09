# usage: runhd.sh OUTDIR FRAMES SCRIPT
S=${HD3D_WORK:-$PWD}; R=${UC:-../ultracombo}/run
O=$1; N=$2; SC=$3
rm -rf $O; mkdir -p $O; ln -s $S/hd3d $O/hd-backgrounds; cd $O
KI2_WAV=$O/a.wav KI2_DSW=fffff1ff SDL_AUDIODRIVER=dummy KI2_TRAINING=4400 ${UC:-../ultracombo}/ultracombo --data-dir $O --game ki1 --rom $R/ki-l15d.u98 --sound $R --disk $R/kinst.chd --set system.training=yes --set system.training_p2_health=low --set system.training_refill=no --set video.hd_backgrounds=yes --headless $N --shot-every 2 --script "$SC" --load $S/fat/start.state 2>&1 | grep -v "^frame" | tail -3
