#!/bin/bash
# Build a current OpenSSH server for the phone into guest/opt/ssh. Fetches a
# compiler for Maemo's C library, which the one for the rest of guest/ is too
# new for, and the sources.
set -e -o pipefail
cd "$(dirname "$0")"
here=$PWD
host=arm-maemo-linux-gnueabi
work=${WORK:-$here/build-openssh}
# Maemo's headers are from before inline functions were standardised
export CFLAGS="-O2 -fgnu89-inline -ffunction-sections -fdata-sections"

fetch() {       # URL SHA256 DIRECTORY
    local file=$work/${1##*/}
    [ -e "$file" ] || curl -fL -o "$file" "$1"
    echo "$2  $file" | sha256sum -c --quiet
    rm -rf "${work:?}/$3"
    mkdir "$work/$3"
    tar -xf "$file" -C "$work/$3" --strip-components=1
}

mkdir -p "$work"
release=https://github.com/hbirchtree/coffeecutie-automation-tools/releases/download
fetch $release/v2.3-maemo/maemo_arm-maemo-linux-gnueabi_gcc16.2.0-glibc2.5-linux2.6.28_ti-sgx.tar.xz \
    95509eced92d0961b8730d7dd62612e11f9284bdfc47933b494835e45d40324b toolchain
fetch https://cdn.openbsd.org/pub/OpenBSD/LibreSSL/libressl-4.4.1.tar.gz \
    290cdf1b53c086255dc302f118b98602a444e9ae6d11e9bfdd8c9b1b60aa3a22 libressl
fetch https://cdn.openbsd.org/pub/OpenBSD/OpenSSH/portable/openssh-10.6p2.tar.gz \
    9ae44872090cf2f06b3cf9ff147e7f16f309671340763ed2f99248398ae29d5b openssh

PATH=$work/toolchain/bin:$PATH

# LibreSSL needs these names, which are newer than Maemo's C library
cat > "$work/endian-names.h" <<'END'
#include <byteswap.h>
#define be32toh(x) bswap_32(x)
#define be64toh(x) bswap_64(x)
#define le32toh(x) (x)
#define le64toh(x) (x)
#define htobe32(x) bswap_32(x)
#define htobe64(x) bswap_64(x)
#define htole32(x) (x)
#define htole64(x) (x)
END

cd "$work/libressl"
./configure --host=$host --prefix="$work/crypto" --disable-shared \
    --disable-tests \
    CPPFLAGS="-D_GNU_SOURCE -include $work/endian-names.h"
make -j"$(nproc)" -C crypto
make -C crypto install
make -C include install

cd "$work/openssh"
path=/usr/bin:/bin:/usr/sbin:/sbin
# The kernel has no seccomp, so limits have to confine the process that talks
# to strangers. Without the one for files, with which Linux refuses to poll.
sed -i 's/select_works_with_rlimit=no/select_works_with_rlimit=yes/' configure
LIBS="-lpthread -lrt" ./configure CPPFLAGS=-DSANDBOX_SKIP_RLIMIT_NOFILE \
    --host=$host --prefix=/opt/ssh --sysconfdir=/opt/ssh \
    --libexecdir=/opt/ssh --with-ssl-dir="$work/crypto" --without-zlib \
    --with-privsep-user=nobody --with-privsep-path=/opt/ssh/empty \
    --with-pid-dir=/var/run --with-sandbox=rlimit \
    --with-default-path=$path --with-superuser-path=$path \
    --disable-utmp --disable-utmpx --disable-wtmp --disable-wtmpx \
    --disable-lastlog --without-pie
# Maemo's account "user" has "!" for a password. That should keep out
# passwords, not keys.
sed -i 's/^#define LOCKED_PASSWD.*//' config.h
make -j"$(nproc)" sshd sshd-session sshd-auth
mkdir -p "$here/opt/ssh"
for program in sshd sshd-session sshd-auth; do
    $host-strip -o "$here/opt/ssh/$program" $program
done
mkdir -p "$here/opt/ssh/empty"
cat > "$here/opt/ssh/sshd_config" <<'END'
# Keys only: Maemo's passwords are the same on every phone
PasswordAuthentication no
KbdInteractiveAuthentication no
PermitRootLogin prohibit-password
HostKey /opt/ssh/ssh_host_ed25519_key
AuthorizedKeysFile /opt/ssh/authorized_keys
Subsystem sftp internal-sftp
END
# Different on every computer, but the same for every phone made here
[ -e "$here/opt/ssh/ssh_host_ed25519_key" ] ||
    ssh-keygen -q -t ed25519 -N "" -C n900 \
        -f "$here/opt/ssh/ssh_host_ed25519_key"
cd "$here"
[ ! -e initramfs.cpio ] || python3 mkinitramfs.py initramfs.cpio
echo "Built. Next: set ssh in config.yml, see config.example.yml"
