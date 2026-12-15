#!/usr/bin/env python3
"""Let Maemo 5 use today's HTTPS sites.

The phone's SSL libraries stop at TLS 1.0, which most servers refuse. This
proxy accepts the phone's old TLS, and talks modern TLS to the real server,
whose certificate it checks against this computer's list of authorities.

QEMU's user-mode network starts one copy for each connection that the phone
makes to 10.0.2.100:8080, with the connection as standard input (see run.sh).
Nothing listens on this computer.

    https_proxy.py --make-ca    create the authority, if there is none yet

The phone trusts the authority in ca.pem through the guest overlay. Its key,
ca.key, never leaves this directory: whoever has it can impersonate any site
towards this emulated phone, but not towards anything else.

Only the Python standard library and the openssl command are needed.
"""
import hashlib
import ipaddress
import os
import secrets
import select
import socket
import ssl
import subprocess
import sys
import tempfile
import warnings

HERE = os.path.dirname(os.path.abspath(__file__))
CA, CA_KEY = os.path.join(HERE, "ca.pem"), os.path.join(HERE, "ca.key")
CACHE = os.path.join(HERE, "cache")
SITE_KEY = os.path.join(CACHE, "site.key")
TIMEOUT = 20            # seconds to connect
IDLE = 300              # seconds without data until a connection is dropped


def openssl(*args, **kwargs):
    return subprocess.run(["openssl", *args], check=True,
                          stdin=subprocess.DEVNULL, capture_output=True,
                          **kwargs)


def publish(path, make):
    """Create a file so that concurrent copies never see half of it."""
    fd, temp = tempfile.mkstemp(dir=os.path.dirname(path))  # mode 0600
    os.close(fd)
    try:
        make(temp)
        os.replace(temp, path)
    except BaseException:
        os.unlink(temp)
        raise


def make_ca():
    os.makedirs(CACHE, mode=0o700, exist_ok=True)
    if not os.path.exists(CA_KEY) or not os.path.exists(CA):
        publish(CA_KEY, lambda f: openssl("genrsa", "-out", f, "2048"))
        # The libraries of 2010 do not all know SHA-256 signatures
        publish(CA, lambda f: openssl(
            "req", "-x509", "-new", "-sha1", "-days", "7300", "-key", CA_KEY,
            "-subj", "/O=N900 emulator/CN=N900 emulator local HTTPS proxy",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-out", f))
        os.chmod(CA, 0o644)
    if not os.path.exists(SITE_KEY):
        publish(SITE_KEY, lambda f: openssl("genrsa", "-out", f, "2048"))


def site_certificate(host):
    """Path of a certificate for a host, signed by our authority."""
    with open(CA, "rb") as f:
        name = hashlib.sha256(f.read() + host.encode()).hexdigest()
    path = os.path.join(CACHE, name + ".pem")
    if os.path.exists(path):
        return path
    try:
        alt = f"IP:{ipaddress.ip_address(host)}"
    except ValueError:
        alt = f"DNS:{host}"

    def make(temp):
        with tempfile.TemporaryDirectory(dir=CACHE) as d:
            request, ext = os.path.join(d, "csr"), os.path.join(d, "ext")
            with open(ext, "w") as f:
                f.write(f"subjectAltName={alt}\nbasicConstraints=CA:FALSE\n"
                        "extendedKeyUsage=serverAuth\n")
            # Common names have at most 64 characters
            openssl("req", "-new", "-key", SITE_KEY, "-subj",
                    f"/CN={host[-64:]}", "-out", request)
            openssl("x509", "-req", "-sha1", "-days", "3650", "-in", request,
                    "-CA", CA, "-CAkey", CA_KEY, "-set_serial",
                    str(secrets.randbits(120)), "-extfile", ext, "-out", temp)

    publish(path, make)
    return path


def valid_host(host):
    """Only names that are safe inside an openssl configuration."""
    return (0 < len(host) < 254 and host[0] not in "-." and
            all(c.isascii() and (c.isalnum() or c in "-._:") for c in host))


def read_request(client):
    """Method and target of a proxy request, without reading past its end."""
    data = b""
    while not data.endswith(b"\r\n\r\n"):
        byte = client.recv(1)
        if not byte or len(data) > 16384:
            return None, None
        data += byte
    words = data.split(b"\r\n")[0].decode("latin-1").split()
    return (words[0], words[1]) if len(words) == 3 else (None, None)


def reply(stream, status, text=""):
    body = text.encode()
    stream.sendall(
        f"HTTP/1.1 {status}\r\nContent-Type: text/plain; charset=utf-8\r\n"
        f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n"
        .encode() + body)


def relay(a, b):
    """Copy data both ways until either side closes."""
    peer = {a: b, b: a}
    while True:
        ready = [s for s in peer
                 if isinstance(s, ssl.SSLSocket) and s.pending()]
        ready = ready or select.select(list(peer), [], [], IDLE)[0]
        if not ready:
            return
        for s in ready:
            # What arrived may be part of a record, or not data at all
            s.settimeout(0)
            try:
                data = s.recv(65536)
            except (ssl.SSLWantReadError, BlockingIOError):
                continue
            finally:
                s.settimeout(IDLE)
            if not data:
                return
            peer[s].sendall(data)


def old_tls(client, host):
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    # Old protocol versions and ciphers; this leg stays inside QEMU
    context.set_ciphers("ALL:!aNULL:!eNULL:@SECLEVEL=0")
    context.minimum_version = ssl.TLSVersion.TLSv1
    context.load_cert_chain(site_certificate(host), SITE_KEY)
    return context.wrap_socket(client, server_side=True)


def serve(client):
    client.settimeout(IDLE)
    method, target = read_request(client)
    if method is None:
        return
    host, _, port = target.rpartition(":")
    host = host.strip("[]").lower()
    if method != "CONNECT" or not port.isdigit() or not valid_host(host):
        reply(client, "501 Not Implemented", "Only for HTTPS connections.\n")
        return
    try:
        server = socket.create_connection((host, int(port)), TIMEOUT)
    except (OSError, OverflowError) as e:
        reply(client, "502 Bad Gateway", f"Cannot connect to {host}: {e}\n")
        return
    client.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")

    # Other protocols than TLS pass through unchanged
    ready = select.select([client, server], [], [], IDLE)[0]
    if client not in ready or client.recv(1, socket.MSG_PEEK) != b"\x16":
        relay(client, server)
        return

    modern = ssl.create_default_context()
    modern.set_alpn_protocols(["http/1.1"])
    error = None
    try:
        server = modern.wrap_socket(server, server_hostname=host)
    except OSError as e:
        error = e
    client = old_tls(client, host)
    if error:
        client.recv(65536)
        reason = getattr(error, "verify_message", "") or error
        reply(client, "502 Bad Gateway",
              f"No secure connection to {host}:\n{reason}\n")
        client.unwrap()
        return
    relay(client, server)


def main():
    warnings.simplefilter("ignore", DeprecationWarning)     # TLS 1.0
    if sys.argv[1:] == ["--make-ca"]:
        make_ca()
        return
    # Standard error is the phone's connection, too
    client = socket.socket(fileno=os.dup(0))
    log = os.environ.get("N900_HTTPS_LOG", os.devnull)
    os.dup2(os.open(log, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600), 2)
    try:
        serve(client)
    except (OSError, ValueError) as e:
        print(f"https_proxy: {e!r}", file=sys.stderr)


if __name__ == "__main__":
    main()
