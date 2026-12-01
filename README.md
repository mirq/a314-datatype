# a314pic: picture datatypes that decode on the Raspberry Pi

JPEG, PNG, GIF and WebP datatypes for classic AmigaOS. The Pi decodes, scales,
quantizes and dithers; the Amiga only copies the result into its bitmaps.

| Part | Runs on | Installed as |
|---|---|---|
| `a314pic.datatype` | Amiga | `SYS:Classes/DataTypes/` (still pictures) |
| `a314anim.datatype` | Amiga | `SYS:Classes/DataTypes/` (animated GIF, WebP) |
| `A314-*` descriptors | Amiga | `DEVS:DataTypes/` |
| `A314PicTest` | Amiga | `C:` (test tool) |
| `a314pic` service | Pi | `/opt/a314/`, started on demand by a314d |

Developed for the TF4060 (68060, AmigaOS 3.1/3.2/3.9, Pi Zero 2 W) against the
`tf4060` branch of [a314](https://github.com/erique/a314), which must be
installed on both sides.

## Status

Tested on the host, in an emulator and, on 2026-12-01, on a real A4000 with
a TF4060 (68060, AmigaOS 3.9, picture.datatype 45.7, P96 on a Radeon 9200); see
[Testing](#testing) and [On the TF4060](#on-the-tf4060).

## Install

### Raspberry Pi

On a Pi that already runs a314, for instance one set up by tfpi, copy the `pi`
directory over and run

    sudo ./install.sh

It installs the service and Pillow, numpy and lz4 into a314's virtual
environment, registers the service in `/etc/opt/a314/a314d.conf` and restarts
a314d. It can be run again at any time; do so if an a314 update has removed the
service.

### Amiga

Build (VBCC and NDK 3.2; `VBCC` and `NDK32` set, `vc` in the path):

    make                    # into bin/; make CPU=68020 for other processors

Copy the contents of `bin/Classes`, `bin/Devs` and `bin/C` to the same places
on the system volume, then run `AddDataTypes REFRESH` or reboot.
`a314.device` must be installed as usual.

The descriptors have a higher priority (10, animations 20) than the usual
datatypes, so they take over JPEG, PNG, GIF and WebP. There is no fallback: if
the Pi does not answer, opening fails. To go back, remove the `A314-*` files
from `DEVS:DataTypes`.

Try the tool first, it says what happened and how long it took:

    A314PicTest picture.jpg
    A314PicTest picture.jpg NOSHOW SAVE ram:out.iff SET ham 8
    A314PicTest movie.gif ANIM

`ANIM` fetches each frame as it is shown. A click, a key or Ctrl-C ends the
display.

## Preferences

`ENV:A314Pic.prefs` (and `ENVARC:` to keep them), lines of `key = value`; `;`
and `#` start comments. The same keys work with `A314PicTest ... SET`.

| Key | Default | Meaning |
|---|---|---|
| `Path` | `Auto` | `Planar`, `Chunky`, `RGB565`, `RGB24`, `ARGB`; all but `Planar` need picture.datatype 43 |
| `Depth` | `Auto` | planes for planar pictures, 1-8 |
| `Dither` | `FS` | `None`, `Ordered`, `FS` |
| `Quality` | `Normal` | `Full` sends 24 bit rather than 16 for truecolour |
| `HAM` | `No` | `6` or `8`: HAM on native screens (8 needs AGA) |
| `LockToScreen` | `Auto` | dither to the default screen's own colours. `Auto`: on native screens with up to 256 colours |
| `LZ4` | `Yes` | allow compressed bands |
| `Linked` | `Yes` | LZ4 blocks that copy from the rows above and span several bands; `No`: each band on its own |
| `PiPath` | `Yes` | let the Pi read files on PI0: itself |
| `Polled` | `Yes` | take bands by watching A314 memory, not with a message each (much faster; `No` is the older way) |
| `MaxWidth`, `MaxHeight` | `8192` | larger pictures are scaled down |
| `MemShare` | `50` | percent of the largest free block a picture may take |
| `StagingKB` | `12` | A314 memory used while loading; all but 1 KB of what is free if less |
| `Background` | `000000` | colour behind transparent pixels |
| `HelloTimeout`, `Timeout` | `15`, `60` | seconds |

**If you view pictures on their own screen** (MultiView's screen mode), set
`LockToScreen = No`. With `Auto` the picture is dithered to the Workbench
colours, which looks right in a Workbench window but limits a private screen to
those colours too.

After a failed load the reason is in the variable `A314Pic.error`
(`GetEnv A314Pic.error`). On the Pi, see `journalctl -u a314d`.

Pictures keep their true size unless they exceed `MaxWidth`/`MaxHeight`, the
memory share, or what the Pi can decode (40 megapixels; JPEG up to 200).

## How it works

    Amiga                                      Pi
    datatype  --- a314 stream: control --->    a314pic.py  --> worker processes
              <== staging buffer (SRAM) ==>    (decode, scale, dither, c2p)

* The stream carries only small fixed messages: `amiga/protocol.h`, mirrored in
  `pi/a314pic_protocol.py`.
* File data, parameters, palette and pixels go through a staging buffer in A314
  memory, used as two halves so that one side fills while the other empties. On
  the TF4060 only about 14 KB exist and other a314 drivers share them, so the
  size is negotiated: as much as is free less 1 KB, at most 12 KB by default,
  down to 1 KB.
* Pictures are sent as rectangles of up to 16 KB, each an LZ4 block that may
  copy from the 64 KB of pixels before it, cut into pieces that fit half the
  buffer. (A photograph dithered to a palette does not compress one small
  piece at a time; with the rows above in reach it shrinks by a fifth to a
  half.) With `Linked = No`, or an older peer, each piece is a rectangle and
  an LZ4 block of its own.
* On the TF4060, where the processor reaches A314 memory itself, the Amiga
  does not wait for a message per rectangle: it watches a byte of the buffer
  that the Pi writes last, and the Pi reads back a byte the Amiga sets when
  it has copied the rectangle (`struct A314PicSlot` in `amiga/protocol.h`). A
  stream message costs a314d some ten SPI transfers; the buffer is small, so
  there are thousands of rectangles in a large picture.
* A still picture is loaded completely inside `OM_NEW`; the connection is then
  closed and the object is an ordinary picture.
* An animation is also fetched completely in `OM_NEW`, as differences between
  frames, and kept in fast memory. Bitmaps exist only for the frames
  animation.datatype holds. Playing needs neither the Pi nor A314 memory.
* GIF and WebP have two descriptors. The animation one carries 68k code
  (`amiga/animhook.c`) that matches only animated files.
* The Pi caches finished results (64 MB), so reopening a picture costs only
  the transfer.

| Source | |
|---|---|
| `amiga/session.c`, `lz4dec.c`, `prefs.c`, `timing.c`, `animdetect.c` | portable, tested on the host |
| `amiga/link.c`, `engine.c` | a314.device, files, screens |
| `amiga/picclass.c`, `animclass.c`, `library.c` | the datatype classes |
| `pi/` | the service |
| `a314/` | the files needed from a314 |
| `descriptors/make_dtdesc.py` | writes the descriptors |

## Testing

    make test        # host: needs python3, numpy, Pillow, gcc; lz4 optional
    make test-68k    # also runs the portable C and the descriptor hook as 68k
                     # programs under vamos (amitools)
    tests/emu/run.sh # AmigaOS 3.1 in Amiberry, see the script

* The service runs unmodified against a fake a314d, with a fake Amiga written
  in Python and with the Amiga's own C code (under AddressSanitizer, and built
  by vbcc as a big-endian 68060 program).
* The emulator test boots Workbench 3.1 on a 68060 with `fakea314`, which
  provides an `a314.device` with a 14 KB memory region and tunnels it to the
  host. Files are opened through datatypes.library and the pixels the objects
  hold are compared with the sources; repeated loads must not lose memory.

### On the TF4060

Run on 2026-12-01 through `A314PicTest` and MultiView: JPEG, PNG, WebP and
GIF, the chunky, RGB565, RGB24, ARGB and planar paths, animated GIF, and files
from RAM: and PI0:.

The link sets the pace. A 2000 x 3000 picture is 6 MB of 8 bit pixels; with it
already rendered on the Pi:

| | staging | time |
|---|---|---|
| network and PiDisk loaded, a message per band | 1856 bytes | 10.7-11.0 s |
| the same, bands polled | 2752 bytes | 9.1-10.1 s |
| network stopped (`NetShutdown`), a message per band | 8896 bytes | 7.4-7.6 s |
| network stopped, bands polled | 8896 bytes | 6.3-6.7 s |
| network stopped, polled, `Dither = None` | 8896 bytes | 3.4-4.7 s |

That is about 0.86 µs per byte on the wire and 1.1 ms per band: a314d moves
A314 memory over SPI at 12 MHz, and every request to it has a fixed cost. Of
the 14 KB of A314 memory a314eth holds 6 KB and a314fs 4.3 KB. The Pi (a Zero
2 W) takes about 7 s to decode and dither such a picture the first time. Linked
LZ4 blocks and ordered dithering were not measured on the hardware. Scaled to
the screen (`MaxWidth`, `MaxHeight`) the same file opens in 2 to 3.4 s.

Seen there and not explained: while a picture is transferred, other a314
streams (a remote shell, a debugging agent) lost their connections.

animation.datatype 44.18 garbled animations whose width is not a multiple of
64 on that machine, stock IFF ANIM included; the cause was the pitch the
Radeon9200 P96 driver gave off-screen bitmaps (fixed in its release 0.52), not
this class.

### What has not been tested

* Linked LZ4 blocks and the strip-wise ordered dithering on the hardware: the
  Pi ran a service without them when the timings above were taken.
* Native (chip set) screens, HAM pictures shown through the datatype, and
  AmigaOS 3.1 or 3.2 on real hardware: the machine has an RTG Workbench and
  picture.datatype 45.
* Several programs loading pictures at the same time on the Amiga.
* The clockport variants of a314, where bands still take a message each.

### Known limits

* animation.datatype 40 (AmigaOS 3.1) plays an animation once; looping needs
  version 44, which the class asks for with `DTA_Repeat`.
* An animation takes `frames x width x height x depth / 8` bytes of fast
  memory, and is scaled down if that exceeds the memory share. At most 2000
  frames.
* The reported nominal size is the delivered size, also for scaled pictures.
* Saving (`DTM_WRITE` to PNG or JPEG) is not provided.
