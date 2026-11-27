#!/bin/bash
# The real iOS 16.5 system in QEMU as the A40 would start it: sboot (qemuxnu) -> XNU on a Cortex-A53, md0 =
# the boot volume (flashboot.apfs, stage0), md1 = /hakios (root.apfs), the payload's own boot-args, and Apple's
# images on a virtio disk in the phone's "darwin" layout (mkdarwin.py), root_apfs=rvblk0.
#   xnusys.sh SECS [EXTRA BOOT-ARGS]
set -e
S=$(dirname "$(readlink -f "$0")")
R=~/hakios/xnu-kernel-mtk-helio
Q=~/hakios/qemu-sys
SECS=${1:-240}
ARGS="debug=0x8 serial=3 rd=md0 -v cpus=1 virtio_blk=1 root_apfs=rvblk0 ${2:-}"
cd $R
K=$HOME/hakios/xnu-8796-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837
python3 loader/mkpayload.py -o $Q/payload.bin --cmdline "$ARGS" kernel=$K ramdisk=userland/flashboot.apfs ramdisk1=userland/root.apfs
# xnurun.sh's own steps, with the disk added (a copy, so that the repo's script stays as it is)
sed -e 's#-device loader,addr=0x40200000,cpu-num=0 > "$W/qemu.out"#-drive file='"$Q"'/darwin.img,format=raw,if=none,id=d,readonly=on -device virtio-blk-device,drive=d -global virtio-mmio.force-legacy=false -device loader,addr=0x40200000,cpu-num=0 > "$W/qemu.out"#' \
    -e 's#HERE=$(cd "$(dirname "$0")" \&\& pwd)#HERE='"$R"'/loader/sboot#' \
    loader/sboot/xnurun.sh > $Q/xnurun-sys.sh
# ... and the framebuffer (sboot's FB_BASE for qemuxnu, 1080 x 2340 x 4) saved with the logs at the end
sed -i 's#echo "pmemsave $PLEN 4 \\"$W/xnu.len\\"";#echo "pmemsave $PLEN 4 \\"$W/xnu.len\\""; echo "pmemsave 0xEC000000 10108800 \\"$W/fb.raw\\"";#' $Q/xnurun-sys.sh
grep -c 'virtio-blk-device' $Q/xnurun-sys.sh
grep -c 'fb.raw' $Q/xnurun-sys.sh
XNURUN_KEEP=$Q/run XNURUN_LINES=400 bash $Q/xnurun-sys.sh $SECS $Q/payload.bin > $Q/run.out 2>&1 || true
strings -n 3 $Q/run/xnu.log > $Q/xnu.txt
echo "log: $(wc -l < $Q/xnu.txt) lines"
sed -n '/==== sboot/,/==== XNU/p' $Q/run.out | grep -E 'md1|boot-args|payload'
