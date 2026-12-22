# Nokia N900 emulator

<img width="800" height="480" alt="2026-12-15-launcher" src="https://github.com/user-attachments/assets/e3c701da-a021-475a-8407-3ce98aa3c327" />

Runs Maemo 5 (Fremantle) from Nokia's unmodified firmware in QEMU, with
accelerated OpenGL ES 1.1 and 2.0, sound, network, touch screen, keyboard and
accelerometer.

<img width="1440" height="1440" alt="apps" src="https://github.com/user-attachments/assets/8a778de8-21b8-49bb-9c4d-51f1d154380f" />

A lot of applications are able to run in this environment, however it does not emulate lower-level graphics bugs stemming from the PowerVR SGX530, and not its timings either, so games run much faster than they would on real hardware.

This project is not accurately recreating the original NOLO boot environment, and instead boots directly into the kernel, which also grants us support for modifying the kernel command line.

That side, we're able to run things like Bounce Evolution without any issue aside from controlling it:

<img width="800" height="480" alt="bounce-bridge" src="https://github.com/user-attachments/assets/15470ffb-e7f1-4ce1-ba27-ece12e48eb62" />

It consists of QEMU 11.1.4 with a few patches (`patches/qemu/`) and a small
initramfs (`guest/`) that lays replacement libraries over the firmware's while
it boots. Flash contents never change because of it.

## Setup

On Ubuntu 24.04:

    sudo apt install git build-essential ninja-build python3-venv pkg-config \
        libglib2.0-dev libpixman-1-dev libegl-dev libgles-dev libsdl2-dev \
        libpulse-dev libavcodec-dev libswscale-dev gcc-arm-linux-gnueabi \
        e2fsprogs mtools openssl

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
    ./run.sh -d trace:n900_gles_call -D gl.log  # log all OpenGL ES calls

## Settings

Lasting settings go into a file, which `run.sh` and the web page both use:

    cp config.example.yml config.yml

It holds the amount of memory, the speed of the processor, the disk images,
the kernel and its options, a shared directory, the root shell, SSH and more
options for QEMU; the comments in it explain each.
`CONFIG=FILE ./run.sh` uses another file, for example one for another phone, or
`config.android.example.yml` for Android (see below). Reading it needs PyYAML
(`python3-yaml`).

With `cpu_speed: 500` the phone is about as slow as a real N900. That counts
instructions and knows nothing of caches or of how slow the N900's processor is
at some of them, so take it as the best case. The graphics chip keeps the speed
of your computer, unless the system's own GPU driver is used with
`real_drivers.gpu_speed: beaglebone` (see "GPU speed" below).

## Keyboard and buttons

Besides the N900's own keys, the emulator has a full-size keyboard, with Esc,
Tab, Delete, Home, End, Page Up and Down, Alt and all punctuation. The keys F1
to F9 are the buttons and switches on the case:

| Key | Button | Key | Button |
|---|---|---|---|
| F1 | Open or close the slide | F6 | Plug in headphones |
| F2 | Lock switch | F7, F8 | Volume |
| F3 | Camera cover | F9 | Power |
| F4, F5 | Camera, half and fully pressed | | |

QEMU's own window has the layout of US keyboards. The web page instead follows
the layout of your computer, including letters like å, ü and é. There, F11 is
full screen, where Chromium hands over combinations like Ctrl+W, too, and
Ctrl+Alt+G gives the keyboard back to the browser.

At the start of a sentence, Maemo writes capitals by itself, and Shift then
gives small letters. That can be switched off in its settings for text input.

## Console, files and SSH

**Root shell.** The phone's first serial port gets a shell, without a password,
if you ask for one:

    N900_SHELL=1 ./run.sh -serial null -serial mon:stdio

It appears in the terminal some seconds after the start; press Enter for a
prompt. Ctrl-C goes to the phone. Ctrl-A C switches to QEMU's monitor and back,
and Ctrl-A X ends the emulator.

To connect from another terminal instead, as often as you like:

    N900_SHELL=1 ./run.sh -serial null \
        -serial unix:shell.sock,server=on,wait=off
    socat -,raw,echo=0,escape=0x1d UNIX-CONNECT:shell.sock    # Ctrl-] leaves

**Kernel log.** The other serial port, which is the first `-serial` option:

    ./run.sh -serial stdio

**SSH and file copies.** Build a current OpenSSH server for the phone, which
takes about two minutes:

    guest/openssh.sh

Then choose a port and the keys that may log in, in `config.yml`:

    ssh:
      port: 2222
      keys: [~/.ssh/id_ed25519.pub]

From the next start on, it answers once the phone's network is connected, for
`root` and for `user`, the account that Maemo's programs run as:

    ssh -p 2222 root@127.0.0.1
    scp -P 2222 FILE user@127.0.0.1:MyDocs/

The port is only open on 127.0.0.1, also when the web page is open to your
network. Passwords are not accepted, because Maemo's are widely known. If
Maemo's own OpenSSH is installed, it can stay: this one has another port inside
the phone.

The emulator copies everything in `guest/opt/` to `/opt` on the phone's large
storage at each start, so other programs can be added there, too, followed by
`make -C guest`. Files that you remove from `guest/opt/` stay on the phone.

## Sharing a directory

A directory of your computer can appear in the phone, as the folder `host` in
its documents (`/home/user/MyDocs/host`):

    SHARE=~/maemo-files ./run.sh
    SHARE=~/maemo-files SHARE_READ_ONLY=1 ./run.sh
    SHARE=~/maemo-files webrtc/n900_webrtc.py

It shows up once the network is connected. Changes on either side reach the other
within two seconds or so, and programs can be started from there.

Unless it is read-only, everything that runs in the phone can change and delete
what is in the directory, with your rights, but nothing outside of it. So share
one that is meant for this. Links that point out of the directory lead into the
phone's own files there.

The phone uses the NFS client of its own kernel. QEMU starts the server,
`share/nfs_server.py`, by itself; no other computer can reach it.

## Android

NITDroid, Android 2.3.7 for the N900, runs as well. It needs three files from
its archives in one directory: `N12_UMay.tar.bz2`, `N12_update_2.3.7.tar.bz2` and
`nitdroid-kernel-2.6.28-07_7-rc7_armel.deb`.

    sudo apt install fakeroot
    tools/mknitdroid.py DIRECTORY
    CONFIG=config.android.example.yml ./run.sh

The first start takes about a minute. To go on without a Google account, scroll
down to "Skip" on that screen. Maemo's flash image is needed too, but Maemo and
its changes stay as they are.

For the network, turn on Wi-Fi in Android's settings. It connects to "QEMU" by
itself, also after the next start. Today's HTTPS sites work in all programs that
use Android's own certificates.

<img width="480" height="800" alt="nitdroid" src="https://github.com/user-attachments/assets/53a242d6-935a-43be-99dc-a211c77e6c81" />

Android turns its screen off after a minute. F2, "Lock" on the web page, turns it
on again; touching it does not. The time is in Android's display settings.

After an update of this project, run `tools/mknitdroid.py` again. Android and
what you have changed in it stay; only its boot files are made anew. To use
Android's own GPU driver (`real_drivers` in the settings) with an image that an
older version of this project made, delete `images/nitdroid/emmc.img` and
`images/nitdroid/changes` before that. This resets Android.

## Maemo Leste

[Maemo Leste](https://leste.maemo.org/) is a current Linux system with Maemo's
desktop. Download and unpack its image for the N900 (`maemo-leste-*-n900-*.img`),
then:

    tools/mkleste.py maemo-leste-...-n900-....img
    CONFIG=config.leste.example.yml ./run.sh

The desktop appears after two to three minutes, and the first start takes longer.
It uses its own drivers for the GPU and Wi-Fi, which sees the network "QEMU".
Touching a dark screen only turns it on.

## Package sources

The servers that Maemo knows are Nokia's and no longer useful. To use others,
write them into `guest/sources.list` in apt's format. A comment above a line is
its name in Maemo's Application Manager:

    # maemo.org Extras
    deb http://example.org/extras/ fremantle-1.3 free non-free
    # Nokia system software
    deb http://example.org/fremantle/ssu/mr0/ ./

Then run `make -C guest` and restart the emulator. The list replaces Maemo's own
for `apt-get` and the Application Manager while the emulator runs; flash is not
changed, and without the file Maemo's own is back. Use `http://`, as Maemo's SSL
is too old for most servers.

A new phone connects to the network only after you have answered its first
screen. Nokia's signing key expired in 2012, so `apt-get` warns about packages
from Nokia. It also refuses everything from the Ovi store ("Handler silently
failed"), like on a real N900: download those packages and install them with
`dpkg -i`.

## In a web browser

`webrtc/n900_webrtc.py` starts the emulator and shows it on a web page, with
sound, microphone, camera, keyboard, touch, the notification light and, on a
phone, its vibration and motion sensor:

    sudo apt install gstreamer1.0-nice gir1.2-gst-plugins-base-1.0 \
        gir1.2-gst-plugins-bad-1.0
    webrtc/n900_webrtc.py                     # for this computer
    webrtc/n900_webrtc.py --listen 0.0.0.0    # for others on the network

Anyone who has the printed address controls the device.

<img width="844" height="390" alt="webrtc-page" src="https://github.com/user-attachments/assets/b6a6064d-ea8b-48f4-9e3e-d5199db799c4" />

"Webcam" lets the N900's cameras see through yours, for the viewfinder and for
photos. Your camera runs only while a program on the N900 uses one of its own.
On a phone, the N900's main camera gets the one on the back and its front camera
the other. Otherwise, programs see a test picture.

## Other boards

The same QEMU has two more devices, despite this project's name: the Samsung
Galaxy S III (`-M i9300`, Exynos 4412 with a Mali-400 GPU) and the Nexus 7 of
2013 (`-M asusflo`, Snapdragon APQ8064 with an Adreno 320 GPU). They run
Android from the original firmware (CyanogenMod 11 or Samsung's own on the
S III, Google's factory images 4.3, 4.4 and 6.0 on the Nexus 7) or mainline
Linux. What is emulated, and how to start them by hand, is in QEMU's
documentation, in the patches: `docs/system/arm/exynos.rst` and
`docs/system/arm/asusflo.rst`.

`run.py` starts them from a settings file like the N900's, with a `board:`
line; it builds Android's disks from the firmware the first time:

    cp config.i9300.example.yml config.i9300.yml      # and fill in its paths
    ./run.py --config config.i9300.yml
    ./run.py --config config.i9300.yml --print        # just the QEMU command
    webrtc/qemu_webrtc.py --config config.i9300.yml   # in a web browser

`config.asusflo.example.yml` is the same for the Nexus 7. `config.yml` stays the
N900's, and `run.sh` only starts the N900. The web page takes its buttons from
the device: Power, Menu, Home, Back and volume on the S III, Power and volume on
the Nexus 7, where touches and keys reach Android through a USB touch screen
and keyboard (`usb_input`), as its own touch controller is not emulated.
`webrtc/qemu_webrtc.py --qmp SOCKET` shows any QEMU started with
`-display dbus,p2p=yes`; `webrtc/n900_webrtc.py` is the same program.

`tools/i9300/` and `tools/asusflo/` have what `run.py` uses to build the disks,
and tests that boot mainline Linux on each device and run kmscube on its GPU
(`test-kmscube.sh`, `test-asusflo.sh`), with the kernel and disk images in
`images/i9300/` and `images/asusflo/`.

## How it works

| Directory | Contents |
|---|---|
| `patches/qemu/` | OMAP3430 and N900 models with GPU and Wi-Fi chip, the Galaxy S III and Nexus 7 (2013), and a few general fixes |
| `guest/` | Overlay for Maemo: OpenGL ES, camera, video, keyboard, Ethernet, "no SIM card" |
| `https/` | Proxy that lets Maemo's browser open today's HTTPS sites |
| `share/` | Server for the shared directory |
| `webrtc/` | Access from a web browser, for each of the devices |
| `tools/` | Firmware unpacker, makers of disk images, C++ examples; `i9300/` and `asusflo/` for the other devices |

**Graphics.** By default, the SGX530 GPU is not used. Maemo's EGL and OpenGL ES
libraries are replaced by ones that pass each call to the host's OpenGL ES
driver. That renders off-screen and needs no display server. Both ends are
generated from `guest/gles_api.py`. For Android, the same code makes one library
with EGL and both versions of OpenGL ES; `setprop debug.egl.hw 0`, then `stop`
and `start` in a root shell switch to Android's software renderer.

**The systems' own drivers.** Without any replacements for graphics or the
network, start with `REAL_GPU=1` and `REAL_WIFI=1`, or use `real_drivers` in the
settings:

- GPU: The kernel driver, shader compiler and OpenGL ES libraries run as they
  are, on an emulated SGX530 that draws on this computer's processor. The chip's
  firmware is loaded but not run: QEMU reads its command queues instead. These
  differ between versions of the driver, and it knows those of Maemo (1.3.13),
  NITDroid (1.5.15) and Maemo Leste (1.17). Bounce
  Evolution runs at 30 to 60 pictures per second on a fast desktop computer.
  Depth and stencil values are lost between renders of the same picture, which
  happens when a program reads pixels back halfway. Test scenes mostly look the
  same as with the replacement libraries, but neither is a reference for the real
  chip's exact pixels. For its speed, see below.
- Wi-Fi: Nokia's `wl12xx` driver and network daemons use an emulated WL1251, which
  sees one open network, "QEMU". Encrypted and ad hoc networks are not emulated.
  This also works for NITDroid, where Wi-Fi then has to be told once to use
  "QEMU", and with the driver of current Linux versions.

**GPU speed.** By default the emulated GPU is as fast as this computer can
draw, usually far faster than a phone's. To see how a program would run on a real
chip, set the speed in the settings, or `GPU_SPEED=beaglebone` for `run.sh`:

```yaml
cpu_speed: 500                  # the processor about as slow as the N900's
real_drivers:
  gpu: true
  gpu_speed: beaglebone
```

The emulator then counts what the chip would do for each picture: shader
instructions, values for the shaders, texture reads and cache misses, pixels,
vertices and triangles. The driver is told that the picture is done only when a
real chip would have finished it, by the phone's clock. The phone's processor
goes on meanwhile, as on a real phone, so a program that waits for the GPU gets
fewer pictures per second, and one that does not keeps going.

- Only for `real_drivers.gpu`. The replacement libraries are not affected.
- The numbers come from the same chip, an SGX530, in a BeagleBone Black (200
  MHz, faster memory). The N900's chip is slower, so this is still the best case.
  A profile for the N900 itself needs measurements on a phone.
- Measured against the BeagleBone, half of the test cases are within 16 %, and a
  scene of 7200 small textured triangles takes 7.4 ms instead of 9.0. Trilinear
  filtering comes out up to 1.5 times too slow, very small pictures too fast.
- It goes well with `cpu_speed`: then the phone's clock follows the emulated
  instructions, and when this computer emulates the processor slower than a
  real one, the GPU gets more time to draw as well. A picture that this computer
  draws slower than the chip would is late anyway, which can happen with scenes
  of many small triangles.
- `-trace sgx530_time` shows for each part of the work how long the chip would
  take and when the emulation finished it.

[docs/sgx530.md](docs/sgx530.md) compares the emulated GPU with a real one, lists
the measured times, and has two traps of Nokia's driver for those who port
programs to the N900.

Without the emulator, a desktop OpenGL ES and EGL that behave like Nokia's
driver (the same limits, formats, 76 MB of GPU memory, waits and frame times,
with Nokia's own shader compiler run under qemu-user) is now part of a separate
repository, mobile-gpu-workbench, together with similar work for Adreno GPUs.
It uses the measurements in [docs/sgx530.md](docs/sgx530.md).

The GPU would not have been possible without the documentation in
[powervr_sgx](https://github.com/The1TrueJoe/powervr_sgx) by Joseph Telaak (MIT
license), which is about the closely related SGX545. No code is from there.

**Camera.** The image processor is not emulated either. A small library
(`guest/devices.c`, `guest/camera.c`), loaded into every program, answers for
`/dev/video0` and `/dev/video1` and gets its pictures from QEMU. Flash, focus and
exposure settings are accepted and ignored.

**Video.** Maemo decodes video with TI's programs on the DSP. Neither is
emulated: the same library (`guest/dsp.c`) answers for the DSP's driver, and QEMU
decodes with libavcodec. The limits are those of the N900: MPEG-4, Xvid, H.263,
H.264 (Baseline profile only), WMV 9 and VC-1, up to 864x480 or 720x576, and not
faster than 30 pictures of 848x480 per second. Recording video does not work.

**HTTPS.** Maemo's SSL stops at TLS 1.0. QEMU starts `https/https_proxy.py` for
each HTTPS connection, which talks modern TLS to the server and checks its
certificate. Its certificate authority is created on the first build and is
different on every computer. Keep `https/ca.key` private. Only programs that
follow Maemo's proxy setting use it. Android has no such setting for Wi-Fi, so
`guest/android_https.c` sends all connections to port 443 there.

**Android's network.** Android 2.3 knows no Ethernet. `guest/android_net.c`, a
driver for the same Ethernet chip that Maemo uses, and `guest/wpa_supplicant.c`
take the places of the Wi-Fi driver and `wpa_supplicant` and report a wireless
network.

**Not emulated:** modem (reported as "no SIM card"), Bluetooth and recording
video.

## Changing QEMU

`qemu/` is a Git repository with the patches as commits on the branch `n900`.
Commit there, then refresh the patches:

    rm patches/qemu/*
    git -C qemu format-patch -N --zero-commit --no-signature \
        -o ../patches/qemu v11.1.4

After changes to `guest/gles_api.py`, `make -C guest` updates the generated file
in `qemu/`. Both ends must match, so rebuild QEMU as well,
`ninja -C qemu/build`, and run `tools/mknitdroid.py` for Android.
