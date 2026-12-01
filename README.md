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

Tested on the host and in an emulator (see [Testing](#testing)). **Not yet run
on real hardware.** Read [What has not been tested](#what-has-not-been-tested)
before relying on it.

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
| `PiPath` | `Yes` | let the Pi read files on PI0: itself |
| `MaxWidth`, `MaxHeight` | `8192` | larger pictures are scaled down |
| `MemShare` | `50` | percent of the largest free block a picture may take |
| `StagingKB` | `4` | A314 memory used while loading (less if short) |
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
  size is negotiated, 4 KB by default, down to 1 KB.
* Pictures are sent as rectangles that fit half the buffer, LZ4 compressed when
  that saves at least 15 %.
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

### What has not been tested

* Anything on real hardware: the real `a314-tf.device`, the SPI bus, speed.
  Emulator and host timings say nothing about the TF4060.
* picture.datatype 43 and later (AmigaOS 3.9, 3.2): the chunky, truecolour and
  alpha paths. Their data is checked up to the sink on the host, but
  `PDTM_WRITEPIXELARRAY` has never been called.
* RTG screens, including the truecolour display of `A314PicTest`.
* The shortcut for files on PI0: with a real a314fs. The service side and the
  fallback to sending the file are tested; `NameFromLock` on a314fs is not.
* HAM pictures shown through the datatype (the data is verified through
  `A314PicTest SAVE`).
* Several programs loading pictures at the same time on the Amiga.
* Installation on a Pi (`install.sh` was tried against a scratch directory).

### Known limits

* animation.datatype 40 (AmigaOS 3.1) plays an animation once; looping needs
  version 44, which the class asks for with `DTA_Repeat`.
* An animation takes `frames x width x height x depth / 8` bytes of fast
  memory, and is scaled down if that exceeds the memory share. At most 2000
  frames.
* The reported nominal size is the delivered size, also for scaled pictures.
* Saving (`DTM_WRITE` to PNG or JPEG) is not provided.

### Suggested first run on hardware

1. Install both sides; check `A314PicTest small.png NOSHOW`.
2. The same with a large JPEG, once from the Amiga's disk and once from PI0:
   (the output says whether the Pi read the file itself).
3. Repeat with the network and disk drivers loaded, and note the staging size.
4. MultiView on a JPEG, a transparent PNG, an animated GIF.
5. On 3.9/3.2 with RTG: JPEG, palette PNG and a PNG with alpha.
6. `systemctl stop a314d` during a load: the Amiga must report an error after
   the time limit, not hang.
