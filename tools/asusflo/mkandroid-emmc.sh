#!/bin/sh
# Build an eMMC image for the stock Android 4.3 (JSS15J) on asusflo: a GPT
# with the partitions fstab.flo names, the stock system and boot images,
# and fresh ext4 file systems for cache, persist and userdata.
# usage: mkandroid-emmc.sh SYSTEM.EXT4 BOOT.IMG OUT.IMG
set -e
SYS=$1; BOOT=$2; OUT=$3
T=$(dirname "$OUT")
rm -f "$OUT"
truncate -s 2560M "$OUT"
# name size(MiB)
sgdisk -o "$OUT" >/dev/null
n=1
for p in boot:22 recovery:22 misc:1 persist:16 cache:64 metadata:1 \
         system:$(( ($(stat -c %s "$SYS") + 1048575) / 1048576 )) userdata:0; do
    name=${p%%:*}; size=${p#*:}
    if [ "$size" = 0 ]; then
        sgdisk -n $n:0:0 -c $n:$name "$OUT" >/dev/null
    else
        sgdisk -n $n:0:+${size}M -c $n:$name "$OUT" >/dev/null
    fi
    n=$((n + 1))
done
sgdisk -p "$OUT" | tail -9
# start sector and size in sectors of each partition, read before writing
for i in 1 2 3 4 5 6 7 8; do
    eval $(sgdisk -i $i "$OUT" | awk -v i=$i '/First sector/ {f=$3} /Last sector/ {l=$3} END {print "S" i "=" f "; N" i "=" (l-f+1)}')
done
put() {   # write file $2 into partition $1
    eval s=\$S$1
    dd if="$2" of="$OUT" bs=512 seek=$s conv=notrunc status=none
}
fresh() { # fresh ext4 filling partition $1
    eval s=\$S$1 n=\$N$1
    rm -f "$T/fs.tmp"; truncate -s $((n * 512)) "$T/fs.tmp"
    # features Linux 3.4 knows
    mkfs.ext4 -q -F -O ^metadata_csum,^64bit,^metadata_csum_seed,^orphan_file -I 256 "$T/fs.tmp"
    dd if="$T/fs.tmp" of="$OUT" bs=512 seek=$s conv=notrunc status=none
    rm -f "$T/fs.tmp"
}
put 1 "$BOOT"
put 7 "$SYS"
fresh 4; fresh 5; fresh 8
sgdisk -v "$OUT" | tail -1
