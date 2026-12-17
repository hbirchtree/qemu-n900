#!/bin/sh
# Start the emulated N900. Extra arguments go to QEMU, for example:
#   ./run.sh -display none
#   ./run.sh -d trace:n900_gles_call -D gl.log
#   SHARE=DIRECTORY ./run.sh            # appears as MyDocs/host in the phone
#   SHARE=DIRECTORY SHARE_READ_ONLY=1 ./run.sh
#   N900_SHELL=1 ./run.sh -serial null -serial mon:stdio    # root shell
#   SSH_PORT=2222 ./run.sh              # SSH, for this computer only
#   REAL_GPU=1 REAL_WIFI=1 ./run.sh     # Nokia's own drivers for these
#   GPU_SPEED=beaglebone REAL_GPU=1 ./run.sh    # with the speed of that GPU
#   CONFIG=FILE ./run.sh                # instead of config.yml
# Lasting settings belong in config.yml, see config.example.yml.
# Changes are kept in images/{flash,emmc}.qcow2, unless config.yml has another
# place; delete both for a fresh phone.
set -e
here=$(cd "$(dirname "$0")" && pwd)

# Settings from the file, unless the environment has others
config_memory=256
[ -n "$CONFIG" ] || [ ! -e "$here/config.yml" ] || CONFIG=$here/config.yml
if [ -n "$CONFIG" ]; then
    config=$("$here/tools/config.py" "$CONFIG")
    eval "$config"
    if [ -z "${SHARE+set}" ]; then
        SHARE=$config_share
        SHARE_READ_ONLY=${SHARE_READ_ONLY-$config_share_read_only}
    fi
    N900_SHELL=${N900_SHELL-$config_root_shell}
    SSH_PORT=${SSH_PORT-$config_ssh_port}
    REAL_GPU=${REAL_GPU-$config_real_gpu}
    REAL_WIFI=${REAL_WIFI-$config_real_wifi}
    GPU_SPEED=${GPU_SPEED-$config_gpu_speed}
    eval "set -- $config_options \"\$@\""
    case " $* " in
    *" -icount "*) ;;
    *)  if [ -n "$config_icount_shift" ]; then
            set -- -icount "shift=$config_icount_shift,align=on" "$@"
        fi ;;
    esac
fi
# The kernel has 384 MB of addresses for RAM and drivers together, and by
# default keeps 128 for the drivers. Current ones reach more RAM in another way.
vmalloc=
if [ "$config_memory" -gt 256 ] && [ "$config_memory" -le 352 ] &&
        [ "$config_initrd" != none ]; then
    vmalloc=" vmalloc=$((384 - config_memory))M"
fi

# The initramfs for another system than Maemo has none of our extras
if [ -n "$config_initrd" ] && [ -n "$SHARE$SSH_PORT$N900_SHELL" ]; then
    echo "share, ssh and root_shell need the initramfs for Maemo," \
        "without kernel.initrd in the settings" >&2
    exit 1
fi

if [ -n "$SHARE" ]; then
    shared_directory=$(cd "$SHARE" && pwd)      # before changing directory
fi
cd "$here"
PATH=$PWD/qemu/build:$PATH      # qemu-img

# Disk images are only read. What the phone writes goes to a file of its own.
changes=${config_changes:-$PWD/images}
mkdir -p "$changes"
image_info() {          # FILE NAME
    qemu-img info -U "$1" | sed -n "s/^$2: //p" |
        sed 's/.* (actual path: \(.*\))$/\1/'
}
for disk in flash emmc ${config_sd:+sd}; do
    eval "image=\${config_$disk:-\$PWD/images/$disk.img}"
    case $disk$(image_info "$image" 'virtual size') in
    emmc*|sd*|*"(276824064 bytes)"*) ;;
    *)  echo "$image is not a flash image made by tools/mkflash.py" >&2
        exit 1 ;;
    esac
    changed=$changes/$disk.qcow2
    if [ ! -e "$changed" ]; then
        size=
        if [ $disk = sd ]; then         # cards have a power of two
            bytes=$(image_info "$image" 'virtual size' |
                sed 's/.*(\([0-9]*\) bytes).*/\1/')
            size=1073741824
            while [ $size -lt "$bytes" ]; do
                size=$((size * 2))
            done
        fi
        qemu-img create -q -f qcow2 -b "$image" \
            -F "$(image_info "$image" 'file format')" "$changed" $size
        continue
    fi
    original=$(image_info "$changed" 'backing file')
    if [ -n "$original" ] && [ ! "$original" -ef "$image" ]; then
        echo "$changed has the changes to another image than $image." \
            "Choose another directory for images.changes in the settings." >&2
        exit 1
    fi
done
# Commas separate the options of -drive
changes=$(printf %s "$changes" | sed 's/,/,,/g')

# A directory of this computer for the phone (share/nfs_server.py)
share=
share_option=
if [ -n "$SHARE" ]; then
    export N900_SHARE="$shared_directory" N900_SHARE_RO="$SHARE_READ_ONLY"
    export N900_SHARE_ID=$$     # stays the same when QEMU takes over below
    share_option=" N900_SHARE=$([ -n "$SHARE_READ_ONLY" ] && echo ro || echo rw)"
    share=,guestfwd=tcp:10.0.2.101:2049-cmd:share/nfs_server.py
fi

# SSH to the server from guest/openssh.sh, for this computer only
ssh=
ssh_option=
if [ -n "$SSH_PORT" ]; then
    if [ ! -e guest/opt/ssh/sshd ]; then
        echo "SSH needs a server, build it with guest/openssh.sh" >&2
        exit 1
    fi
    keys=guest/opt/ssh/authorized_keys
    if [ -n "$config_ssh_keys" ] &&
            ! printf '%s\n' "$config_ssh_keys" | cmp -s - $keys; then
        printf '%s\n' "$config_ssh_keys" > $keys
        python3 guest/mkinitramfs.py guest/initramfs.cpio
    fi
    if [ ! -e $keys ]; then
        echo "SSH needs to know your key, see ssh in config.example.yml" >&2
        exit 1
    fi
    ssh_option=" N900_SSH=1"
    ssh=,hostfwd=tcp:127.0.0.1:$SSH_PORT-:2222
fi

# Network, if QEMU was built with libslirp, with a proxy for HTTPS sites that
# no longer accept the phone's old SSL (https/https_proxy.py)
case " $* " in
*" -nic "*|*" -net "*|*" -netdev "*) ;;
*)  if qemu/build/qemu-system-arm -M n900 -netdev help | grep -qx user; then
        proxy=tcp:10.0.2.100:8080-cmd:https/https_proxy.py
        set -- -nic "user${REAL_WIFI:+,model=wl1251},guestfwd=$proxy$share$ssh" \
            "$@"
        share=
        ssh=
    fi ;;
esac
if [ -n "$share$ssh" ]; then
    echo "SHARE and SSH_PORT need QEMU's user network, without options of your own" >&2
    exit 1
fi

# Without the chips, Nokia's drivers would leave the screen black
for chip in ${REAL_GPU:+sgx530} ${REAL_WIFI:+wl1251}; do
    if ! qemu/build/qemu-system-arm -trace help | grep -q "^${chip}_"; then
        echo "qemu/ is older than this and has no $chip. Apply the new patches" \
            "in patches/qemu and build it again." >&2
        exit 1
    fi
done

if [ -n "$config_initrd" ]; then
    command_line=                       # NITDroid understands the last two
else
    command_line=" ubi.mtd=rootfs${N900_SHELL:+ N900_SHELL=1}$share_option$ssh_option"
fi
command_line="$command_line${REAL_GPU:+ N900_REAL_GPU=1}${REAL_WIFI:+ N900_REAL_WIFI=1}"
command_line="console=ttyS2,115200n8$command_line$vmalloc"

# The emulated GPU takes as long as a real one, by the phone's clock
if [ -n "$REAL_GPU" ] && [ -n "$GPU_SPEED" ]; then
    set -- -global "sgx530.profile=$GPU_SPEED" "$@"
fi
if [ -n "$config_sd" ]; then
    set -- -drive "if=sd,file=$changes/sd.qcow2,format=qcow2" "$@"
fi
if [ "$config_initrd" != none ]; then
    set -- -initrd "${config_initrd:-guest/initramfs.cpio}" "$@"
fi

exec qemu/build/qemu-system-arm -M n900 -m "$config_memory" \
    -kernel "${config_kernel:-images/pr13/00-kernel-2.6.28-20103103+0m5.bin}" \
    -append "$command_line${config_kernel_options:+ $config_kernel_options}" \
    -drive "if=mtd,file=$changes/flash.qcow2,format=qcow2" \
    -drive "if=sd,file=$changes/emmc.qcow2,format=qcow2" "$@"
