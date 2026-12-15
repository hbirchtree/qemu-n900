# Nokia N900 emulator

Runs Maemo 5 (Fremantle) from Nokia's unmodified firmware in QEMU, with
accelerated OpenGL ES 1.1 and 2.0, sound, network, touch screen, keyboard and
accelerometer.

It consists of QEMU 11.1.4 with four patches (`patches/qemu/`) and a small
initramfs (`guest/`) that lays replacement libraries over the firmware's while
it boots. Flash contents never change because of it.

## Setup

On Ubuntu 24.04:

    sudo apt install git build-essential ninja-build python3-venv pkg-config \
        libglib2.0-dev libpixman-1-dev libegl-dev libgles-dev libsdl2-dev \
        libpulse-dev gcc-arm-linux-gnueabi e2fsprogs mtools openssl

    ./setup.sh

This fetches QEMU into `qemu/`, applies the patches and builds both parts.

The firmware is Nokia's and not included. Two files are needed:

    ./setup.sh firmware \
        RX-51_2009SE_20.2010.36-2_PR_COMBINED_MR0_ARM.bin \
        RX-51_2009SE_10.2010.13-2.VANILLA_PR_EMMC_MR0_ARM.bin

Then start it:

    ./run.sh

The first boot takes a little longer. All changes go to
`images/{flash,emmc}.qcow2`; delete both for a fresh phone. Arguments of
`run.sh` are passed to QEMU:

    ./run.sh -display none
    ./run.sh -icount shift=1,align=on           # about as slow as a real N900
    ./run.sh -d trace:n900_gles_call -D gl.log  # log all OpenGL ES calls

## In a web browser

`webrtc/n900_webrtc.py` starts the emulator and shows it on a web page, with
sound, microphone, keyboard, touch and a phone's motion sensor:

    sudo apt install gstreamer1.0-nice gir1.2-gst-plugins-base-1.0 \
        gir1.2-gst-plugins-bad-1.0
    webrtc/n900_webrtc.py                     # for this computer
    webrtc/n900_webrtc.py --listen 0.0.0.0    # for others on the network

Anyone who has the printed address controls the device.

## How it works

| Directory | Contents |
|---|---|
| `patches/qemu/` | OMAP3430 and N900 models, and three general fixes |
| `guest/` | Overlay for Maemo: EGL, OpenGL ES, PVR2D, Ethernet, "no SIM card" |
| `https/` | Proxy that lets Maemo's browser open today's HTTPS sites |
| `webrtc/` | Access from a web browser |
| `tools/` | Firmware unpacker, makers of disk images, C++ examples |

**Graphics.** The SGX530 GPU is not emulated. Maemo's EGL and OpenGL ES
libraries are replaced by ones that pass each call to the host's OpenGL ES
driver. That renders off-screen and needs no display server. Both ends are
generated from `guest/gles_api.py`.

**HTTPS.** Maemo's SSL stops at TLS 1.0. QEMU starts `https/https_proxy.py` for
each HTTPS connection, which talks modern TLS to the server and checks its
certificate. Its certificate authority is created on the first build and is
different on every computer. Keep `https/ca.key` private. Only programs that
follow Maemo's proxy setting use it.

**Not emulated:** modem (reported as "no SIM card"), Wi-Fi, Bluetooth, camera
and video DSP.

## Changing QEMU

`qemu/` is a Git repository with the patches as commits on the branch `n900`.
Commit there, then refresh the patches:

    rm patches/qemu/*
    git -C qemu format-patch -N --zero-commit --no-signature \
        -o ../patches/qemu v11.1.4

After changes to `guest/gles_api.py`, `make -C guest` updates the generated file
in `qemu/`. Both ends must match, so rebuild QEMU as well:
`ninja -C qemu/build`.
