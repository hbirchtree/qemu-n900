#!/usr/bin/env python3
"""Build a Galaxy S III (i9300) eMMC image for QEMU from an Android
system tree, without root.

usage:
  mkandroid-emmc.py --system-dir DIR [--updater-script FILE] \
      [--system-img FILE] --out emmc.img

--image NAME=FILE puts a raw (not sparse) ext4 image into partition NAME
(e.g. SYSTEM, CACHE, HIDDEN from factory images converted with
simg2img.py); the partition grows to the image if needed.  --size NAME=MIB
sets a partition's size.

With --system-dir (an unpacked flashable zip: system/ and META-INF/), the
system file system is built with mke2fs -d and owners, modes, SELinux
labels and capabilities from the updater-script's set_metadata lines are
applied with debugfs, symlinks from its symlink() lines added.  With
--system-img, a ready (raw, not sparse) ext4 image is used instead.

The GPT has the partition names and order of the phone (BOTA0 ... USERDATA,
mmcblk0p1-p12), with CACHE, HIDDEN and USERDATA smaller; the others keep
their sizes and start sectors.  EFS, CACHE, HIDDEN and USERDATA get empty
ext4 file systems.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

MiB = 1024 * 1024
SECTOR = 512

# name, size in MiB, file system
LAYOUT = [
    ('BOTA0', 4, None),
    ('BOTA1', 4, None),
    ('EFS', 20, 'ext4'),
    ('PARAM', 8, None),
    ('BOOT', 8, None),
    ('RECOVERY', 8, None),
    ('RADIO', 32, None),
    ('CACHE', 256, 'ext4'),
    ('SYSTEM', 1536, 'system'),
    ('HIDDEN', 64, 'ext4'),
    ('OTA', 8, None),
    ('USERDATA', 2048, 'ext4'),
]
FIRST_SECTOR = 8192
# Features a 3.0 kernel's ext4 understands
EXT4_OPTS = ['-t', 'ext4', '-I', '256', '-b', '4096',
             '-O', '^metadata_csum,^64bit,^orphan_file,^metadata_csum_seed,'
                   '^huge_file,^dir_index']
CRYPT_FOOTER = 16 * 1024


def run(cmd, **kw):
    subprocess.run(cmd, check=True, **kw)


def parse_updater(path):
    """Return (metadata ops, symlinks) from an updater-script."""
    text = open(path).read()
    ops, links = [], []
    for m in re.finditer(r'(set_metadata(?:_recursive)?)\((.*?)\);', text, re.S):
        args = [a.strip() for a in re.split(r',\s*', m.group(2).replace('\n', ' '))]
        path_ = args[0].strip('"')
        kv = {}
        for i in range(1, len(args) - 1, 2):
            kv[args[i].strip('"')] = args[i + 1].strip('"')
        ops.append((m.group(1).endswith('recursive'), path_, kv))
    for m in re.finditer(r'symlink\((.*?)\);', text, re.S):
        args = [a.strip().strip('"') for a in
                re.split(r',\s*', m.group(1).replace('\n', ' '))]
        for link in args[1:]:
            links.append((args[0], link))
    return ops, links


def num(v):
    return int(v, 0) if v.startswith('0x') else int(v, 8) if v.startswith('0') \
        and len(v) > 1 else int(v)


def build_system(src, updater, out, size):
    tmp = tempfile.mkdtemp(dir=os.path.dirname(out))
    root = os.path.join(tmp, 'system')
    shutil.copytree(os.path.join(src, 'system'), root, symlinks=True)
    rec = os.path.join(src, 'recovery')
    if os.path.isdir(rec):
        shutil.copytree(rec, root, symlinks=True, dirs_exist_ok=True)
    ops, links = ([], [])
    if updater:
        ops, links = parse_updater(updater)
    for target, link in links:
        if not link.startswith('/system/'):
            continue
        p = os.path.join(root, link[len('/system/'):])
        os.makedirs(os.path.dirname(p), exist_ok=True)
        if os.path.lexists(p):
            os.unlink(p)
        os.symlink(target, p)

    # Resolve metadata per path
    meta = {}
    all_paths = []
    for dp, dns, fns in os.walk(root):
        rel = '/system' + dp[len(root):]
        all_paths.append((rel, 'd'))
        for n in dns:
            if os.path.islink(os.path.join(dp, n)):
                all_paths.append((rel + '/' + n, 'l'))
        for n in fns:
            full = os.path.join(dp, n)
            all_paths.append((rel + '/' + n, 'l' if os.path.islink(full) else 'f'))
    kinds = dict(all_paths)
    for recursive, path, kv in ops:
        if not path.startswith('/system'):
            continue
        targets = [p for p in kinds if p == path or
                   (recursive and p.startswith(path.rstrip('/') + '/'))]
        for p in targets:
            m = meta.setdefault(p, {})
            for k in ('uid', 'gid', 'capabilities', 'selabel'):
                if k in kv:
                    m[k] = kv[k]
            if recursive:
                if kinds[p] == 'd' and 'dmode' in kv:
                    m['mode'] = kv['dmode']
                elif kinds[p] == 'f' and 'fmode' in kv:
                    m['mode'] = kv['fmode']
            elif 'mode' in kv:
                m['mode'] = kv['mode']

    blocks = (size - CRYPT_FOOTER) // 4096
    run(['mke2fs', '-q'] + EXT4_OPTS + ['-L', 'system', '-E', 'root_owner=0:0',
        '-d', root, out, str(blocks)])

    labels = {}
    cmds = []
    for p, m in sorted(meta.items()):
        fs = p[len('/system'):] or '/'
        kind = kinds[p]
        if 'uid' in m:
            cmds.append('set_inode_field "%s" uid %d' % (fs, num(m['uid'])))
        if 'gid' in m:
            cmds.append('set_inode_field "%s" gid %d' % (fs, num(m['gid'])))
        if 'mode' in m and kind != 'l':
            t = 0o040000 if kind == 'd' else 0o100000
            cmds.append('set_inode_field "%s" mode 0%o' % (fs, t | num(m['mode'])))
        if 'selabel' in m:
            lab = m['selabel']
            if lab not in labels:
                lf = os.path.join(tmp, 'label%d' % len(labels))
                open(lf, 'wb').write(lab.encode() + b'\0')
                labels[lab] = lf
            cmds.append('ea_set -f %s "%s" security.selinux' % (labels[lab], fs))
        caps = num(m.get('capabilities', '0'))
        if caps:
            cf = os.path.join(tmp, 'cap%x' % caps)
            # vfs_cap_data revision 2, effective
            data = (0x02000001).to_bytes(4, 'little') + \
                (caps & 0xffffffff).to_bytes(4, 'little') + bytes(4) + \
                (caps >> 32).to_bytes(4, 'little') + bytes(4)
            open(cf, 'wb').write(data)
            cmds.append('ea_set -f %s "%s" security.capability' % (cf, fs))
    cf = os.path.join(tmp, 'debugfs.cmds')
    open(cf, 'w').write('\n'.join(cmds) + '\n')
    r = subprocess.run(['debugfs', '-w', '-f', cf, out], capture_output=True,
                       text=True)
    errs = [l for l in r.stderr.splitlines() if 'debugfs' not in l]
    if errs:
        print('debugfs:', '\n'.join(errs[:10]), file=sys.stderr)
    shutil.rmtree(tmp)
    print('system: %d files, metadata on %d paths' % (len(kinds), len(meta)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--system-dir')
    ap.add_argument('--updater-script')
    ap.add_argument('--system-img')
    ap.add_argument('--image', action='append', default=[],
                    metavar='NAME=FILE')
    ap.add_argument('--size', action='append', default=[],
                    metavar='NAME=MIB')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()

    images = dict(x.split('=', 1) for x in a.image)
    if a.system_img:
        images.setdefault('SYSTEM', a.system_img)
    sizes = {k: int(v) for k, v in (x.split('=', 1) for x in a.size)}
    layout = []
    for name, size, fs in LAYOUT:
        size = sizes.get(name, size)
        if name in images:
            size = max(size, -(-os.path.getsize(images[name]) // MiB))
            fs = 'image'
        layout.append((name, size, fs))

    total = FIRST_SECTOR * SECTOR + sum(s for _, s, _ in layout) * MiB + MiB
    if os.path.exists(a.out):
        os.unlink(a.out)
    with open(a.out, 'wb') as f:
        f.truncate(total)
    spec = ['label: gpt', 'first-lba: 34']
    start = FIRST_SECTOR
    parts = []
    for name, size, fs in layout:
        spec.append('start=%d, size=%d, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, '
                    'name="%s"' % (start, size * MiB // SECTOR, name))
        parts.append((name, start * SECTOR, size * MiB, fs))
        start += size * MiB // SECTOR
    run(['sfdisk', '-q', a.out], input='\n'.join(spec) + '\n', text=True)

    for name, off, size, fs in parts:
        if not fs:
            continue
        part = a.out + '.' + name.lower()
        if fs == 'image':
            run(['cp', '--sparse=always', images[name], part])
        elif fs == 'system':
            build_system(a.system_dir, a.updater_script, part, size)
        else:
            footer = CRYPT_FOOTER if name == 'USERDATA' else 0
            run(['mke2fs', '-q'] + EXT4_OPTS + ['-L', name.lower(), '-E',
                 'root_owner=0:0', part, str((size - footer) // 4096)])
        run(['dd', 'if=' + part, 'of=' + a.out, 'bs=1M', 'seek=%d' % (off // MiB),
             'conv=notrunc,sparse', 'status=none'])
        os.unlink(part)
    print('wrote', a.out)


if __name__ == '__main__':
    main()
