# PVR personality

`libEGL.so.1` and `libGLESv2.so.2` for x86-64 Linux. Programs draw with this
computer's GPU, through its own drivers, but the libraries behave like Nokia's
driver for the N900's PowerVR SGX530. Run a program with them to find, at your
desk, what would go wrong on the phone:

- **Names and limits.** The same vendor, renderer, version and extension
  strings as Nokia's driver, and its limits: 2048 pixels for textures, 8
  vertex attributes, 8 varying vectors, 128 and 64 uniform vectors, 8 texture
  units, and its shader precisions (`lowp` has 8 bits and a range of ±2
  there).
- **Refusals.** Formats and calls that the SGX530's driver refuses: BGRA, depth
  textures, packed depth and stencil, `GL_RED`, an internal format that differs
  from the format, mipmaps for textures that are not powers of two (drawn
  black), and shaders that use `dFdx` and other words of extensions the driver
  lacks. Programs with too many varyings, uniforms or attributes do not link.
- **76 MB of GPU memory.** Buffers, textures and render buffers count against
  the 76 MB that Nokia's driver gives each program, with its sizes: textures
  that are not powers of two are padded to multiples of 32 pixels, RGB takes
  four bytes a pixel, a 16-bit depth buffer takes four. Calls past the limit
  fail with `GL_OUT_OF_MEMORY`, as on the phone.
- **Waits.** Changing a buffer that the GPU still needs waits until the GPU is
  done, as Nokia's driver does (see `docs/sgx530.md`).
- **Frame time,** with `--speed beaglebone`: frames take as long as the SGX530
  would need for them, from the emulator's cost model (`gpu_speed: beaglebone`).
- **Versions.** Contexts of OpenGL ES 3 are refused with `EGL_BAD_MATCH`, so
  programs that try the highest version first end up with 2.0, as on the
  phone. `EGL_KHR_create_context` is offered, unlike Nokia's, because SDL
  asks for no version without it.
- **Shaders as Nokia's compiler sees them.** Conditions on the macros of
  extensions that the driver lacks, such as `#ifdef
  GL_OES_standard_derivatives`, are false, so the host compiles the same
  branch that the phone would.
- **PVRTC** textures work; the libraries decode them for the host. Like the
  phone, they take `glCompressedTexSubImage2D` only for a whole level.

At the end, a line says how many frames there were, the most GPU memory in
use, and how often a buffer change had to wait.

## Use

```
make -C tools/pvr-personality
tools/pvr-personality/pvr-run ./program
tools/pvr-personality/pvr-run --speed beaglebone ./program
```

The program must use OpenGL ES 2 through EGL, as on the N900: either linked
with `-lEGL -lGLESv2`, or through SDL 2 or GLFW set to OpenGL ES over EGL.
`pvr-run` puts the libraries first in `LD_LIBRARY_PATH`, which works for both,
and sets SDL's hints for OpenGL ES (SDL 3 as well). Desktop OpenGL (GLX,
`libGL`) does not pass through them. The two libraries need each other, so
that whichever a program opens first brings ours in before the host's, which
have the same names.

| Setting | |
|---|---|
| `--speed beaglebone` or `PVR_GPU_SPEED=beaglebone` | Frames take as long as on the chip |
| `--cpu N` or `PVR_CPU_SLOWDOWN=N` | The program's own work between frames takes N times as long; a rough stand-in for the N900's processor |
| `PVR_MEMORY_MB=N` | A different memory limit |
| `PVR_VERBOSE=1` | Says where the program waits for the GPU, why programs are refused and which context versions are refused; 2 adds what each shader is estimated to cost, 3 each scene's time and each allocation, 4 the uniforms counted for each program and each draw's pixels and cost |
| `PVR_QUIET=1` | No line at the end |
| `PVR_SHADER_DIR=dir` | Saves each linked program's sources there, as `N.vert` and `N.frag` |
| `PVR_HOST_EGL`, `PVR_HOST_GLES` | Paths of the host's libraries, if they are not found |

`make test` runs checks without a window.

## How fast it is

The host counts the pixels of each draw with an occlusion query
(`GL_NV_occlusion_query_samples`, which NVIDIA's driver has; without it, each
draw is taken to cover half of the picture). What a shader costs is estimated
from its source: one clock for each component of an operation, half as many in
`mediump` and `lowp`, more for built-in functions, texture reads at their
coordinates' cost. `#if` and `#ifdef` are followed, with the program's own
`#define`s, and of an `if`/`else` chain only the dearest branch counts, as
only one runs. Those numbers come from the emulator: `compare.c` draws ten blended
layers over 800x480 with nine fragment shaders, in Maemo under the emulator
with Nokia's compiler and here:

| Case | Emulator | Here |
|---|---|---|
| Clearing only | 3.0 ms | 3.0 ms |
| One colour | 13.0 ms | 12.6 ms |
| One texture | 19.9 ms | 41.4 ms |
| Three textures | 181 ms | 185 ms |
| Lighting (`normalize`, `dot`, `pow`) | 190 ms | 157 ms |
| Loop of four texture reads | 486 ms | 579 ms |
| `discard` | 142 ms | 128 ms |
| Nine varying values | 98 ms | 110 ms |
| `sin`, `cos`, `exp` in `highp` | 274 ms | 291 ms |

The emulator itself is within about 16 % of a real SGX530 in half of its test
cases (see `docs/sgx530.md`), so expect a frame time within a third or so,
and use it to compare versions of a program rather than as a promise.

Further limits:

- Draws that discard pixels are counted twice the pixels that the host saw, as
  the host does not count discarded ones and the chip shades them all the same.
- Texture cache misses are not known, so textures far smaller than the screen
  area they cover, or far larger, come out too cheap.
- The time of hidden surfaces is estimated from how much was drawn over the
  screen, not from what was really hidden.
- `--cpu` only stretches the time between frames; it knows nothing about the
  N900's processor.

## Not the same as on the phone

- Shaders compile with the host's compiler, which accepts more and makes none
  of the mistakes of Nokia's (see `docs/sgx530.md`). Precision is the host's:
  `lowp` and `mediump` are not cut down.
- `GL_IMG_shader_binary` and `GL_IMG_texture_stream2` are not offered, as the
  host cannot do them. OpenVG is not there.
- EGL configs are the host's, filtered to those that the SGX530 has (16 or 32
  bits of colour, no more than 4 samples).
- A program that draws from a buffer that ran out of memory, or that never
  got data, crashes on the phone; here the draw is left out and a message
  says so.
- Objects shared between contexts are counted once per group of contexts that
  share them; each context takes 420 KB, as with Nokia's driver.

Where the numbers come from: `tools/sgx530/driver_info.c`, run with Nokia's
driver in the emulator. `docs/sgx530.md` has its results.
