#!/usr/bin/env python3
"""Stand-in for a browser: connects to qemu_webrtc.py with GStreamer's
webrtcbin, counts decoded video frames and sound, prints the messages the
bridge sends and sends the key presses given on the command line.

usage: webrtc_client.py URL KEY [--seconds N] [--press NAME[:MS]]...
                        [--touch X,Y] [--save FILE.png]
"""
import argparse
import json
import ssl
import sys
import threading
import time
import urllib.request

import gi
gi.require_version("Gst", "1.0")
gi.require_version("GstSdp", "1.0")
gi.require_version("GstWebRTC", "1.0")
from gi.repository import GLib, Gst, GstSdp, GstWebRTC  # noqa: E402


def request(url, key, method, body=None):
    context = ssl.create_default_context()
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    req = urllib.request.Request(url, data=body, method=method,
                                 headers={"Authorization": "Bearer " + key})
    with urllib.request.urlopen(req, context=context, timeout=20) as r:
        return r.read()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("url")
    parser.add_argument("key")
    parser.add_argument("--seconds", type=float, default=15)
    parser.add_argument("--press", action="append", default=[])
    parser.add_argument("--send", action="append", default=[],
                        help="a data channel message (JSON) to send")
    parser.add_argument("--touch")
    parser.add_argument("--save")
    args = parser.parse_args()
    Gst.init(None)
    offer = json.loads(request(args.url + "/session?codec=VP8", args.key,
                               "POST"))
    stats = {"frames": 0, "size": None, "sound_bytes": 0, "messages": []}
    last = {}

    pipe = Gst.Pipeline.new()
    peer = Gst.ElementFactory.make("webrtcbin", "peer")
    peer.set_property("bundle-policy", "max-bundle")
    pipe.add(peer)
    channel = {}

    def on_channel(_, ch):
        channel["c"] = ch
        ch.connect("on-message-string",
                   lambda c, m: stats["messages"].append(json.loads(m)))

    def on_pad(_, pad):
        if pad.get_direction() != Gst.PadDirection.SRC:
            return
        caps = pad.get_current_caps() or pad.query_caps(None)
        media = caps.get_structure(0).get_string("media")
        print("incoming", media, file=sys.stderr)
        if media == "video":
            desc = ("rtpvp8depay ! vp8dec ! videoconvert ! "
                    "video/x-raw,format=RGB ! appsink name=out "
                    "emit-signals=true sync=false")
        else:
            desc = ("rtpopusdepay ! opusdec ! audioconvert ! "
                    "audio/x-raw,format=S16LE ! appsink name=out "
                    "emit-signals=true sync=false")
        bin_ = Gst.parse_bin_from_description(desc, True)
        sink = bin_.get_by_name("out")

        def sample(s):
            smp = s.emit("pull-sample")
            buf = smp.get_buffer()
            if media == "video":
                st = smp.get_caps().get_structure(0)
                stats["frames"] += 1
                stats["size"] = (st.get_value("width"), st.get_value("height"))
                last["frame"] = (stats["size"], buf.extract_dup(0, buf.get_size()))
            else:
                data = buf.extract_dup(0, buf.get_size())
                stats["sound_bytes"] += len(data)
                stats["loud"] = max(stats.get("loud", 0), max(
                    abs(int.from_bytes(data[i:i + 2], "little", signed=True))
                    for i in range(0, len(data), 64)) if data else 0)
            return Gst.FlowReturn.OK
        sink.connect("new-sample", sample)
        pipe.add(bin_)
        bin_.sync_state_with_parent()
        pad.link(bin_.get_static_pad("sink"))

    peer.connect("on-data-channel", on_channel)
    peer.connect("pad-added", on_pad)
    pipe.set_state(Gst.State.PLAYING)
    _, sdp = GstSdp.SDPMessage.new_from_text(offer["sdp"])
    done = threading.Event()

    def answered(promise, _):
        reply = promise.get_reply()
        if not reply or not reply.has_field("answer"):
            print("no answer:", reply and reply.to_string(), file=sys.stderr)
            return
        answer = reply.get_value("answer")
        peer.emit("set-local-description", answer, Gst.Promise.new())

    def remote_set(promise, _):
        reply = promise.get_reply()
        if reply and reply.has_field("error"):
            print("remote description:", reply.get_value("error"),
                  file=sys.stderr)
        peer.emit("create-answer", None,
                  Gst.Promise.new_with_change_func(answered, None))

    def gathering(p, _):
        if p.get_property("ice-gathering-state") == \
                GstWebRTC.WebRTCICEGatheringState.COMPLETE:
            done.set()

    peer.connect("notify::ice-gathering-state", gathering)
    peer.connect("notify::connection-state", lambda p, _: print(
        "connection:", p.get_property("connection-state").value_nick,
        file=sys.stderr))
    peer.connect("notify::ice-connection-state", lambda p, _: print(
        "ice:", p.get_property("ice-connection-state").value_nick,
        file=sys.stderr))
    peer.emit("set-remote-description",
              GstWebRTC.WebRTCSessionDescription.new(
                  GstWebRTC.WebRTCSDPType.OFFER, sdp),
              Gst.Promise.new_with_change_func(remote_set, None))
    loop = GLib.MainLoop()
    threading.Thread(target=loop.run, daemon=True).start()
    done.wait(10)
    text = peer.get_property("local-description").sdp.as_text()
    request(args.url + "/session/" + offer["id"], args.key, "POST",
            text.encode())

    def send(message):
        if "c" in channel:
            channel["c"].emit("send-string", json.dumps(message))

    start = time.monotonic()
    while "c" not in channel and time.monotonic() - start < 10:
        time.sleep(0.1)
    time.sleep(1)
    for press in args.press:
        name, _, ms = press.partition(":")
        send({"key": [name, True]})
        time.sleep(int(ms or 100) / 1000)
        send({"key": [name, False]})
        time.sleep(0.5)
    for text in args.send:
        send(json.loads(text))
        time.sleep(1)
    if args.touch:
        x, y = (float(v) for v in args.touch.split(","))
        send({"touch": [x, y, True]})
        time.sleep(0.1)
        send({"touch": [x, y, False]})
    while time.monotonic() - start < args.seconds:
        send({})
        time.sleep(1)
    request(args.url + "/session/" + offer["id"], args.key, "DELETE")
    if args.save and "frame" in last:
        (w, h), data = last["frame"]
        import zlib
        import struct
        rows = b"".join(b"\0" + data[y * w * 3:(y + 1) * w * 3]
                        for y in range(h))

        def chunk(t, d):
            return (struct.pack(">I", len(d)) + t + d +
                    struct.pack(">I", zlib.crc32(t + d) & 0xffffffff))
        with open(args.save, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(
                b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    print(json.dumps({k: v for k, v in stats.items()}, default=str))
    pipe.set_state(Gst.State.NULL)


if __name__ == "__main__":
    main()
    sys.stdout.flush()
