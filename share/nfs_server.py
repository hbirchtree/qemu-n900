#!/usr/bin/env python3
"""Share a directory of this computer with the emulated N900.

A small NFS version 3 server. QEMU's user-mode network starts a copy for each
connection that the phone makes to 10.0.2.101:2049, with the connection as
standard input (see run.sh). Nothing listens on this computer, and nothing needs
special privileges.

The phone may connect more than once and expects to find everything as it was
when it comes back. So the first copy stays as long as QEMU runs, and later
copies hand it their connection.

Environment, set by run.sh:
    N900_SHARE      directory to share
    N900_SHARE_RO   not empty: the phone may only read
    N900_SHARE_ID   process number of QEMU
    N900_SHARE_LOG  optional file for error messages

Everyone in the phone has the rights that you have here, but only within the
directory: the server follows no symbolic links. The phone follows those in its
own file system. Files appear there as belonging to the phone's user.
"""
import collections
import errno
import os
import select
import socket
import stat
import struct
import sys
import time
import traceback

ROOT_HANDLE = b"n900-share-root\0"      # also in guest/share.c
PHONE_UID = PHONE_GID = 29999           # "user" and "users" in Maemo
TRANSFER = 32768
MAX_MESSAGE = 1 << 20
OPEN_FILES = 64

NF3REG, NF3DIR, NF3BLK, NF3CHR, NF3LNK, NF3SOCK, NF3FIFO = range(1, 8)
TYPES = {stat.S_IFREG: NF3REG, stat.S_IFDIR: NF3DIR, stat.S_IFBLK: NF3BLK,
         stat.S_IFCHR: NF3CHR, stat.S_IFLNK: NF3LNK, stat.S_IFSOCK: NF3SOCK,
         stat.S_IFIFO: NF3FIFO}

OK = 0
STALE, BADHANDLE, NOT_SYNC, NOTSUPP, SERVERFAULT = 70, 10001, 10002, 10004, \
    10006
ERRORS = {errno.EPERM: 1, errno.ENOENT: 2, errno.EIO: 5, errno.ENXIO: 6,
          errno.EACCES: 13, errno.EEXIST: 17, errno.EXDEV: 18,
          errno.ENODEV: 19, errno.ENOTDIR: 20, errno.EISDIR: 21,
          errno.EINVAL: 22, errno.EFBIG: 27, errno.ENOSPC: 28,
          errno.EROFS: 30, errno.EMLINK: 31, errno.ENAMETOOLONG: 63,
          errno.ENOTEMPTY: 66, errno.EDQUOT: 69, errno.ESTALE: 70,
          errno.ELOOP: 22}

ACCESS_READ, ACCESS_LOOKUP, ACCESS_MODIFY, ACCESS_EXTEND, ACCESS_DELETE, \
    ACCESS_EXECUTE = (1 << i for i in range(6))


class NfsError(Exception):
    def __init__(self, status):
        super().__init__(status)
        self.status = status


class Reader:
    """Arguments of a call, in XDR"""

    def __init__(self, data):
        self.data = data
        self.pos = 0

    def take(self, size):
        if self.pos + size > len(self.data):
            raise ValueError("message too short")
        self.pos += size
        return self.data[self.pos - size:self.pos]

    def u32(self):
        return struct.unpack(">I", self.take(4))[0]

    def u64(self):
        return struct.unpack(">Q", self.take(8))[0]

    def opaque(self):
        size = self.u32()
        data = self.take(size)
        self.take(-size % 4)
        return data

    def name(self):
        name = self.opaque()
        if not name or b"/" in name or b"\0" in name:
            raise NfsError(ERRORS[errno.EACCES])
        if len(name) > 255:
            raise NfsError(ERRORS[errno.ENAMETOOLONG])
        return name


def u32(*values):
    return struct.pack(f">{len(values)}I", *values)


def u64(*values):
    return struct.pack(f">{len(values)}Q", *values)


def opaque(data):
    return u32(len(data)) + data + bytes(-len(data) % 4)


class Node:
    """A file or directory that the phone knows"""

    def __init__(self, number, key, path):
        self.number = number            # in handles, and as inode number
        self.key = key                  # device and inode here
        self.path = path                # tuple of names below the shared one
        self.cookies = {}               # position of names for READDIR


class Files:
    """
    The shared directory. A handle stands for an inode, and each access makes
    sure that it is still where it was. Paths are walked name by name without
    following links, so that nothing outside can be reached.
    """

    def __init__(self, root):
        self.root_fd = os.open(root, os.O_PATH | os.O_DIRECTORY)
        self.instance = os.urandom(8)
        self.nodes = {}                 # number: Node
        self.by_key = {}
        self.open_files = collections.OrderedDict()
        s = os.fstat(self.root_fd)
        self.root = self._node((s.st_dev, s.st_ino), ())

    def _node(self, key, path):
        node = self.by_key.get(key)
        if node is None:
            node = Node(len(self.nodes) + 1, key, path)
            self.nodes[node.number] = self.by_key[key] = node
        node.path = path
        return node

    def handle(self, node):
        if node is self.root:
            return ROOT_HANDLE
        return self.instance + struct.pack(">Q", node.number)

    def find(self, handle):
        if handle == ROOT_HANDLE:
            return self.root
        if len(handle) != 16:
            raise NfsError(BADHANDLE)
        node = self.nodes.get(struct.unpack(">Q", handle[8:])[0])
        if handle[:8] != self.instance or node is None:
            raise NfsError(STALE)
        return node

    def directory(self, path):
        """Descriptor of a directory, to be closed"""
        fd = os.dup(self.root_fd)
        for name in path:
            try:
                below = os.open(name, os.O_PATH | os.O_DIRECTORY |
                                os.O_NOFOLLOW, dir_fd=fd)
            finally:
                os.close(fd)
            fd = below
        return fd

    def reach(self, node):
        """Descriptor (O_PATH) and status of a node, if it is still there"""
        if node is self.root:
            return os.dup(self.root_fd), os.fstat(self.root_fd)
        try:
            parent = self.directory(node.path[:-1])
            try:
                fd = os.open(node.path[-1], os.O_PATH | os.O_NOFOLLOW,
                             dir_fd=parent)
            finally:
                os.close(parent)
        except OSError:
            raise NfsError(STALE) from None
        s = os.fstat(fd)
        if (s.st_dev, s.st_ino) != node.key:
            os.close(fd)
            raise NfsError(STALE)
        return fd, s

    def status(self, node):
        fd, s = self.reach(node)
        os.close(fd)
        return s

    def child(self, node, name, fd):
        """Node and status of a name in a directory that is open as fd"""
        s = os.stat(name, dir_fd=fd, follow_symlinks=False)
        return self._node((s.st_dev, s.st_ino), node.path + (name,)), s

    def file(self, node, write):
        """Descriptor for reading, or for both, that stays open for a while"""
        key = node.number, write
        fd = self.open_files.get(key)
        if fd is None:
            path_fd, s = self.reach(node)
            try:
                if not stat.S_ISREG(s.st_mode):
                    raise NfsError(ERRORS[errno.EISDIR if stat.S_ISDIR(
                        s.st_mode) else errno.EINVAL])
                fd = os.open(f"/proc/self/fd/{path_fd}",
                             os.O_RDWR if write else os.O_RDONLY)
            finally:
                os.close(path_fd)
            self.open_files[key] = fd
            if len(self.open_files) > OPEN_FILES:
                os.close(self.open_files.popitem(last=False)[1])
        else:
            self.open_files.move_to_end(key)
        return fd

    def close_file(self, node):
        for write in False, True:
            fd = self.open_files.pop((node.number, write), None)
            if fd is not None:
                os.close(fd)

    def moved(self, old, new):
        """Adjust what is known after a directory or file was renamed"""
        for node in self.nodes.values():
            if node.path[:len(old)] == old:
                node.path = new + node.path[len(old):]


class Server:
    """Protocol, procedures named as in RFC 1813"""

    def __init__(self, root, read_only):
        self.files = Files(root)
        self.read_only = read_only
        self.uid = os.getuid()
        self.groups = {os.getgid(), *os.getgroups()}
        self.verifier = os.urandom(8)
        self.procedures = {
            0: lambda a: b"", 1: self.getattr, 2: self.setattr,
            3: self.lookup, 4: self.access, 5: self.readlink, 6: self.read,
            7: self.write, 8: self.create, 9: self.mkdir, 10: self.symlink,
            11: self.mknod, 12: self.remove, 13: self.rmdir, 14: self.rename,
            15: self.link, 16: self.readdir, 17: self.readdirplus,
            18: self.fsstat, 19: self.fsinfo, 20: self.pathconf,
            21: self.commit,
        }
        # What follows the status if a call fails: "no attributes", as often
        # as the reply to this call has room for them
        self.failure_size = {1: 0, 2: 2, 7: 2, 8: 2, 9: 2, 10: 2, 11: 2,
                             12: 2, 13: 2, 14: 4, 15: 3, 21: 2}

    def call(self, message):
        """Reply to a message, or None if there is none"""
        r = Reader(message)
        transaction, kind, version = r.u32(), r.u32(), r.u32()
        if kind != 0:
            return None
        program, program_version, procedure = r.u32(), r.u32(), r.u32()
        for _ in "credentials", "verifier":
            r.u32()
            r.opaque()
        accepted = u32(transaction, 1, 0, 0, 0)
        if version != 2:
            return u32(transaction, 1, 1, 0, 2, 2)
        if program != 100003:
            return accepted + u32(1)
        if program_version != 3:
            return accepted + u32(2, 3, 3)
        if procedure not in self.procedures:
            return accepted + u32(3)
        try:
            return accepted + u32(0) + self.procedures[procedure](r)
        except ValueError:
            return accepted + u32(4)
        except NfsError as e:
            status = e.status
        except OSError as e:
            status = ERRORS.get(e.errno, ERRORS[errno.EIO])
        except Exception:
            traceback.print_exc()
            status = SERVERFAULT
        return accepted + u32(0, status) + \
            u32(*[0] * self.failure_size.get(procedure, 1))

    # Parts of messages

    def attributes(self, node, s):
        kind = TYPES.get(stat.S_IFMT(s.st_mode), NF3REG)
        mine = s.st_uid == self.uid
        mode = stat.S_IMODE(s.st_mode)
        if self.read_only:
            mode &= ~0o222
        def moment(ns):
            seconds, ns = divmod(max(ns, 0), 1000000000)
            return u32(min(seconds, 0xffffffff), ns)
        return u32(kind, mode, s.st_nlink, PHONE_UID if mine else 65534,
                   PHONE_GID if s.st_gid in self.groups else 65534) + \
            u64(s.st_size, s.st_blocks * 512, 0, 1, node.number) + \
            moment(s.st_atime_ns) + moment(s.st_mtime_ns) + \
            moment(s.st_ctime_ns)

    def post(self, node, s=None):
        """Attributes after the operation, if they can be had"""
        try:
            return u32(1) + self.attributes(node, s or self.files.status(node))
        except (OSError, NfsError):
            return u32(0)

    def change(self, node):
        """Attributes before (left out) and after a change"""
        return u32(0) + self.post(node)

    def new(self, node, s, parent):
        """Common end of calls that create something"""
        return u32(OK, 1) + opaque(self.files.handle(node)) + \
            self.post(node, s) + self.change(parent)

    def writable(self):
        if self.read_only:
            raise NfsError(ERRORS[errno.EROFS])

    def settings(self, r):
        """Attributes to set: mode, size, access and modification time"""
        mode = r.u32() if r.u32() else None
        for _ in "owner", "group":      # stay as they are
            if r.u32():
                r.u32()
        size = r.u64() if r.u32() else None
        times = []
        for _ in "access", "modification":
            how = r.u32()
            times.append(None if how == 0 else time.time_ns() if how == 1 else
                         r.u32() * 1000000000 + r.u32())
        return mode, size, times

    def apply(self, node, fd, s, settings):
        mode, size, times = settings
        path = f"/proc/self/fd/{fd}"
        if size is not None:
            os.truncate(self.files.file(node, True), size)
        if mode is not None and not stat.S_ISLNK(s.st_mode):
            os.chmod(path, mode & 0o1777)       # no set-user-ID here
        if times != [None, None] and not stat.S_ISLNK(s.st_mode):
            s = os.fstat(fd)
            os.utime(path, ns=(
                s.st_atime_ns if times[0] is None else times[0],
                s.st_mtime_ns if times[1] is None else times[1]))

    def within(self, node):
        """Descriptor of a directory node"""
        fd, s = self.files.reach(node)
        if not stat.S_ISDIR(s.st_mode):
            os.close(fd)
            raise NfsError(ERRORS[errno.ENOTDIR])
        return fd

    # Procedures

    def getattr(self, r):
        node = self.files.find(r.opaque())
        return u32(OK) + self.attributes(node, self.files.status(node))

    def setattr(self, r):
        node = self.files.find(r.opaque())
        settings = self.settings(r)
        guard = (r.u32(), r.u32()) if r.u32() else None
        self.writable()
        fd, s = self.files.reach(node)
        try:
            if guard and guard != divmod(s.st_ctime_ns, 1000000000):
                raise NfsError(NOT_SYNC)
            self.apply(node, fd, s, settings)
        finally:
            os.close(fd)
        return u32(OK) + self.change(node)

    def lookup(self, r):
        parent = self.files.find(r.opaque())
        name = r.name()
        fd = self.within(parent)
        try:
            if name in (b".", b".."):
                path = parent.path[:-1] if name == b".." else parent.path
                above = self.files.directory(path)
                s = os.fstat(above)
                os.close(above)
                node = self.files._node((s.st_dev, s.st_ino), path)
            else:
                node, s = self.files.child(parent, name, fd)
        finally:
            os.close(fd)
        return u32(OK) + opaque(self.files.handle(node)) + \
            self.post(node, s) + self.post(parent)

    def access(self, r):
        node = self.files.find(r.opaque())
        wanted = r.u32()
        s = self.files.status(node)
        shift = 6 if s.st_uid == self.uid else \
            3 if s.st_gid in self.groups else 0
        bits = s.st_mode >> shift & 7
        allowed = 0
        if bits & 4:
            allowed |= ACCESS_READ
        if bits & 2 and not self.read_only:
            allowed |= ACCESS_MODIFY | ACCESS_EXTEND | ACCESS_DELETE
        if bits & 1:
            allowed |= ACCESS_LOOKUP if stat.S_ISDIR(s.st_mode) \
                else ACCESS_EXECUTE
        return u32(OK) + self.post(node, s) + u32(wanted & allowed)

    def readlink(self, r):
        node = self.files.find(r.opaque())
        fd, s = self.files.reach(node)
        try:
            target = os.readlink(b"", dir_fd=fd)
        except FileNotFoundError:
            raise NfsError(ERRORS[errno.EINVAL]) from None
        finally:
            os.close(fd)
        return u32(OK) + self.post(node, s) + opaque(target)

    def read(self, r):
        node = self.files.find(r.opaque())
        offset, count = r.u64(), min(r.u32(), TRANSFER)
        fd = self.files.file(node, False)
        data = os.pread(fd, count, offset)
        s = os.fstat(fd)
        end = offset + len(data) >= s.st_size
        return u32(OK) + self.post(node, s) + u32(len(data), end) + \
            opaque(data)

    def write(self, r):
        node = self.files.find(r.opaque())
        offset, count = r.u64(), r.u32()
        r.u32()
        data = memoryview(r.opaque())[:count]
        self.writable()
        fd = self.files.file(node, True)
        done = 0
        while done < len(data):
            done += os.pwrite(fd, data[done:], offset + done)
        # As safe as what any other program here has written
        return u32(OK, 0) + self.post(node, os.fstat(fd)) + u32(done, 2) + \
            self.verifier

    def create(self, r):
        parent = self.files.find(r.opaque())
        name = r.name()
        how = r.u32()
        settings = self.settings(r) if how < 2 else None
        # Kept in the times, so that a repeated call recognizes its own file
        mark = [t * 1000000000 for t in struct.unpack(">2I", r.take(8))] \
            if how == 2 else None
        self.writable()
        directory = self.within(parent)
        try:
            flags = os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK
            mode = 0o644
            if settings and settings[0] is not None:
                mode = settings[0] & 0o777
            try:
                fd = os.open(name, flags | (os.O_EXCL if how else 0), mode,
                             dir_fd=directory)
            except FileExistsError:
                if how != 2:
                    raise
                s = os.stat(name, dir_fd=directory, follow_symlinks=False)
                if [s.st_atime_ns, s.st_mtime_ns] != mark:
                    raise
                fd = os.open(name, flags, dir_fd=directory)
            try:
                if mark:
                    os.utime(fd, ns=tuple(mark))
                node, s = self.files.child(parent, name, directory)
                if settings:
                    self.apply(node, fd, s, settings)
                s = os.fstat(fd)
            finally:
                os.close(fd)
        finally:
            os.close(directory)
        return self.new(node, s, parent)

    def mkdir(self, r):
        parent = self.files.find(r.opaque())
        name = r.name()
        mode = self.settings(r)[0]
        self.writable()
        fd = self.within(parent)
        try:
            os.mkdir(name, 0o755 if mode is None else mode & 0o1777, dir_fd=fd)
            node, s = self.files.child(parent, name, fd)
        finally:
            os.close(fd)
        return self.new(node, s, parent)

    def symlink(self, r):
        parent = self.files.find(r.opaque())
        name = r.name()
        self.settings(r)
        target = r.opaque()
        self.writable()
        fd = self.within(parent)
        try:
            os.symlink(target, name, dir_fd=fd)
            node, s = self.files.child(parent, name, fd)
        finally:
            os.close(fd)
        return self.new(node, s, parent)

    def mknod(self, r):
        raise NfsError(NOTSUPP)

    def remove(self, r):
        parent = self.files.find(r.opaque())
        name = r.name()
        self.writable()
        fd = self.within(parent)
        try:
            self.files.close_file(self.files.child(parent, name, fd)[0])
            os.unlink(name, dir_fd=fd)
        finally:
            os.close(fd)
        return u32(OK) + self.change(parent)

    def rmdir(self, r):
        parent = self.files.find(r.opaque())
        name = r.name()
        self.writable()
        fd = self.within(parent)
        try:
            os.rmdir(name, dir_fd=fd)
        finally:
            os.close(fd)
        return u32(OK) + self.change(parent)

    def rename(self, r):
        source, old = self.files.find(r.opaque()), r.name()
        target, new = self.files.find(r.opaque()), r.name()
        self.writable()
        source_fd = self.within(source)
        try:
            target_fd = self.within(target)
            try:
                os.rename(old, new, src_dir_fd=source_fd,
                          dst_dir_fd=target_fd)
            finally:
                os.close(target_fd)
        finally:
            os.close(source_fd)
        self.files.moved(source.path + (old,), target.path + (new,))
        return u32(OK) + self.change(source) + self.change(target)

    def link(self, r):
        node = self.files.find(r.opaque())
        parent, name = self.files.find(r.opaque()), r.name()
        self.writable()
        fd, _ = self.files.reach(node)
        try:
            directory = self.within(parent)
            try:
                os.link(f"/proc/self/fd/{fd}", name, dst_dir_fd=directory,
                        follow_symlinks=True)
            finally:
                os.close(directory)
        finally:
            os.close(fd)
        return u32(OK) + self.post(node) + self.change(parent)

    def entries(self, node):
        """
        Names in a directory after a given position. Positions belong to names
        for good, as the phone may delete files while it reads the list.
        """
        path_fd = self.within(node)
        try:
            fd = os.open(".", os.O_RDONLY | os.O_DIRECTORY, dir_fd=path_fd)
        finally:
            os.close(path_fd)
        try:
            names = [os.fsencode(n) for n in os.listdir(fd)]
        finally:
            os.close(fd)
        present = set(names)
        node.cookies = {n: c for n, c in node.cookies.items() if n in present}
        last = max(node.cookies.values(), default=2)
        for name in sorted(present - node.cookies.keys()):
            last += 1
            node.cookies[name] = last
        return [(b".", 1), (b"..", 2), *node.cookies.items()]

    def list(self, r, plus):
        node = self.files.find(r.opaque())
        after = r.u64()
        r.take(8)
        space = r.u32()
        if plus:
            space = r.u32()
        space = min(space, TRANSFER) - 256
        s = self.files.status(node)
        out, end = [], True
        names = self.entries(node)
        fd = self.within(node)
        try:
            for name, cookie in names:
                if cookie <= after:
                    continue
                try:
                    if name == b".":
                        child, cs = node, s
                    elif name == b"..":
                        above = self.files.directory(node.path[:-1])
                        cs = os.fstat(above)
                        os.close(above)
                        child = self.files._node((cs.st_dev, cs.st_ino),
                                                 node.path[:-1])
                    else:
                        child, cs = self.files.child(node, name, fd)
                except OSError:
                    continue            # just deleted
                entry = u32(1) + u64(child.number) + opaque(name) + \
                    u64(cookie)
                if plus:
                    entry += self.post(child, cs) + u32(1) + \
                        opaque(self.files.handle(child))
                space -= len(entry)
                if space < 0:
                    if not out:
                        raise NfsError(10005)   # reply too small for any
                    end = False
                    break
                out.append(entry)
        finally:
            os.close(fd)
        return u32(OK) + self.post(node, s) + bytes(8) + b"".join(out) + \
            u32(0, end)

    def readdir(self, r):
        return self.list(r, False)

    def readdirplus(self, r):
        return self.list(r, True)

    def fsstat(self, r):
        node = self.files.find(r.opaque())
        v = os.fstatvfs(self.files.root_fd)
        return u32(OK) + self.post(node) + \
            u64(v.f_blocks * v.f_frsize, v.f_bfree * v.f_frsize,
                v.f_bavail * v.f_frsize, v.f_files, v.f_ffree, v.f_favail) + \
            u32(0)

    def fsinfo(self, r):
        node = self.files.find(r.opaque())
        # Sizes; the largest file; time resolution; links, symbolic links,
        # same limits everywhere and times that can be set
        return u32(OK) + self.post(node) + \
            u32(TRANSFER, TRANSFER, 4096, TRANSFER, TRANSFER, 4096,
                TRANSFER) + u64((1 << 63) - 1) + u32(0, 1, 0x1b)

    def pathconf(self, r):
        node = self.files.find(r.opaque())
        return u32(OK) + self.post(node) + u32(1024, 255, 1, 1, 0, 1)

    def commit(self, r):
        node = self.files.find(r.opaque())
        return u32(OK) + self.change(node) + self.verifier


class Connection:
    """One TCP connection of the phone, with RPC messages in records"""

    def __init__(self, sock):
        self.sock = sock
        self.sock.settimeout(60)
        # QEMU connects us through TCP on the loopback device
        self.tcp = sock.family == socket.AF_INET
        if self.tcp:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.input = bytearray()
        self.message = bytearray()

    def receive(self, server):
        """Returns False at the end of the connection"""
        data = self.sock.recv(1 << 18)
        if self.tcp:
            # QEMU's side holds back the end of a message until we have
            # acknowledged the rest, which otherwise takes 40 ms. The system
            # forgets this setting again and again.
            self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_QUICKACK, 1)
        if not data:
            return False
        self.input += data
        while len(self.input) >= 4:
            mark = struct.unpack_from(">I", self.input)[0]
            size = mark & 0x7fffffff
            if size + len(self.message) > MAX_MESSAGE:
                raise ValueError("message too long")
            if len(self.input) < 4 + size:
                break
            self.message += self.input[4:4 + size]
            del self.input[:4 + size]
            if mark >> 31:
                message, self.message = bytes(self.message), bytearray()
                reply = server.call(message)
                if reply is not None:
                    self.sock.sendall(u32(1 << 31 | len(reply)) + reply)
        return True


def alive(process):
    try:
        os.kill(process, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        pass
    return True


def peer_uid(sock):
    credentials = sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, 12)
    return struct.unpack("3i", credentials)[1]


def serve(server, doorbell, first, qemu):
    """Answer all connections until QEMU is gone"""
    connections = {first: Connection(first)}
    while alive(qemu):
        ready = select.select([doorbell, *connections], [], [], 2)[0]
        for sock in ready:
            if sock is doorbell:
                other, _ = doorbell.accept()
                with other:
                    other.settimeout(2)
                    if peer_uid(other) != os.getuid():
                        continue
                    _, fds, _, _ = socket.recv_fds(other, 1, 1)
                    other.sendall(b"!")
                for fd in fds:
                    new = socket.socket(fileno=fd)
                    connections[new] = Connection(new)
                continue
            try:
                if connections[sock].receive(server):
                    continue
            except (OSError, ValueError) as e:
                print(f"nfs_server: {e!r}", file=sys.stderr)
            del connections[sock]
            sock.close()


def main():
    root = os.environ["N900_SHARE"]
    qemu = int(os.environ["N900_SHARE_ID"])
    # Standard output and error are the phone's connection, too
    connection = socket.socket(fileno=os.dup(0))
    log = os.environ.get("N900_SHARE_LOG", os.devnull)
    os.dup2(os.open(log, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600), 2)
    os.dup2(os.open(os.devnull, os.O_RDWR), 0)
    os.dup2(0, 1)

    address = f"\0n900-share-{os.getuid()}-{qemu}"
    while True:
        doorbell = socket.socket(socket.AF_UNIX)
        try:
            doorbell.bind(address)
        except OSError:
            # There is a server already: give it this connection
            with doorbell:
                try:
                    doorbell.settimeout(5)
                    doorbell.connect(address)
                    if peer_uid(doorbell) != os.getuid():
                        sys.exit("nfs_server: somebody else has the address")
                    socket.send_fds(doorbell, [b"?"], [connection.fileno()])
                    if doorbell.recv(1):
                        return
                except OSError:
                    time.sleep(.1)
            continue
        doorbell.listen(8)
        os.umask(0)                     # the phone has applied its own
        serve(Server(root, bool(os.environ.get("N900_SHARE_RO"))), doorbell,
              connection, qemu)
        return


if __name__ == "__main__":
    main()
