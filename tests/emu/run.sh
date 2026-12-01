#!/usr/bin/env bash
# Runs the datatypes on a real AmigaOS 3.1 in Amiberry, with fakea314 instead
# of the A314 and bridge.py joining it to the real service, then compares the
# pixels the datatype objects held with the source files.
#
# Needs: VBCC, NDK32, vc in PATH; an AGA Kickstart 3.1; a bootable Workbench
# 3.1 directory (it is copied, never changed); Xephyr; python3 with numpy and
# Pillow; Amiberry with bsdsocket emulation.
#
#   KICKSTART=~/ROMs/kick40068.A1200 WORKBENCH=~/amiga/wb ./run.sh [workdir]
#
# workdir must be visible to the emulator (a Flatpak cannot see /tmp).

set -e

HERE=$(dirname "$(readlink -f "$0")")
TOP=$HERE/../..
E=$(readlink -f -m "${1:-$HOME/a314pic-emutest}")
AMIBERRY=${AMIBERRY:-/var/lib/flatpak/exports/bin/com.blitterstudio.amiberry}
XDISPLAY=${XDISPLAY:-:8}
PORT=4314

: "${KICKSTART:?set KICKSTART to an AGA Kickstart 3.1 ROM}"
: "${WORKBENCH:?set WORKBENCH to a Workbench 3.1 directory}"
: "${NDK32:?}"
[ ! -e "$E" ] || { echo "$E exists; remove it or name another" ; exit 1 ; }

mkdir -p "$E"
cp -a "$WORKBENCH" "$E/wb"
make -s -C "$TOP" BIN="$E/build" >"$E/build.log" 2>&1 ||
	{ cat "$E/build.log" ; exit 1 ; }

W=$E/wb
mkdir -p "$W/out" "$W/test"
cp "$E"/build/Classes/DataTypes/* "$W/Classes/DataTypes/"
cp "$E"/build/Devs/DataTypes/* "$W/Devs/DataTypes/"
cp "$E/build/C/A314PicTest" "$W/C/"
for p in fakea314 dttest ; do
	vc +aos68k -c99 -cpu=68060 -O2 -I"$NDK32/Include_H" "$HERE/$p.c" \
		-o "$W/test/$p" -lamiga >>"$E/build.log" 2>&1 ||
		{ cat "$E/build.log" ; exit 1 ; }
done
# Exact colours, so that pixels can be compared.
printf 'LockToScreen = No\n' >"$W/Prefs/Env-Archive/A314Pic.prefs"

(cd "$HERE/.." && PYTHONDONTWRITEBYTECODE=1 python3 - "$W/test" <<'EOF'
import sys
import images

def write(name, data):
    with open(f'{sys.argv[1]}/{name}', 'wb') as f:
        f.write(data)

blocks = images.blocks()
write('blocks.png', images.encode(blocks, 'PNG'))
write('blocks.gif', images.encode(blocks, 'GIF'))
write('blocks.webp', images.encode(blocks, 'WEBP', lossless=True))
write('gradient.jpg', images.encode(images.gradient(320, 200), 'JPEG',
                                    quality=95))
write('big.jpg', images.encode(images.gradient(1280, 960), 'JPEG',
                               quality=90))
write('holes.png', images.encode(images.holes(), 'PNG'))
write('corrupt.jpg', images.encode(images.gradient(), 'JPEG')[:300])
write('anim.gif', images.animation('GIF')[0])
write('anim.webp', images.animation('WEBP')[0])
EOF
)

printf 'Run >NIL: Execute S:a314test\n' >>"$W/S/User-Startup"
cat >"$W/S/a314test" <<EOF
FailAt 100
Wait 8
Run >NIL: SYS:test/fakea314 >SYS:out/fake.log $PORT
Wait 3
CD SYS:test
Stack 20000
SYS:C/A314PicTest blocks.png NOSHOW >SYS:out/tool.txt
SYS:C/A314PicTest big.jpg NOSHOW >>SYS:out/tool.txt
SYS:C/A314PicTest gradient.jpg NOSHOW SET ham 8 >>SYS:out/tool.txt
SYS:C/A314PicTest anim.gif ANIM NOSHOW >>SYS:out/tool.txt
SYS:test/dttest SYS:out blocks.png blocks.gif blocks.webp gradient.jpg big.jpg holes.png anim.gif anim.webp corrupt.jpg >SYS:out/dt.txt
; The same again and again must not use up memory.
SYS:test/dttest T: blocks.png big.jpg anim.gif corrupt.jpg >SYS:out/dt2.txt
Avail FLUSH >NIL:
Avail >SYS:out/avail1.txt
SYS:test/dttest T: blocks.png big.jpg anim.gif corrupt.jpg >>SYS:out/dt2.txt
SYS:test/dttest T: blocks.png big.jpg anim.gif corrupt.jpg >>SYS:out/dt2.txt
SYS:test/dttest T: blocks.png big.jpg anim.gif corrupt.jpg >>SYS:out/dt2.txt
SYS:test/dttest T: blocks.png big.jpg anim.gif corrupt.jpg >>SYS:out/dt2.txt
SYS:test/dttest T: blocks.png big.jpg anim.gif corrupt.jpg >>SYS:out/dt2.txt
Delete >NIL: T:#?.raw
Avail FLUSH >NIL:
Avail >SYS:out/avail2.txt
Echo >SYS:out/done "done"
EOF

cat >"$E/test.uae" <<EOF
use_gui=no
kickstart_rom_file=$(readlink -f "$KICKSTART")
chipset=aga
chipset_compatible=A1200
cpu_type=68040
cpu_model=68060
fpu_model=68060
cpu_24bit_addressing=false
cpu_speed=max
cpu_compatible=false
cachesize=0
chipmem_size=4
z3mem_size=64
bsdsocket_emu=true
sound_output=none
gfx_width=1024
gfx_height=768
gfx_width_windowed=1024
gfx_height_windowed=768
filesystem2=rw,DH0:Test:$W,0
uaehf0=dir,rw,DH0:Test:$W,0
EOF

cleanup()
{
	# Amiberry ignores SIGTERM; only ours is killed.
	for p in $(pgrep -x amiberry) ; do
		if tr '\0' ' ' <"/proc/$p/cmdline" | grep -qF "$E/test.uae" ; then
			kill -9 "$p"
		fi
	done
	[ -z "$BRIDGE" ] || kill "$BRIDGE" 2>/dev/null || true
	[ -z "$XSERVER" ] || kill "$XSERVER" 2>/dev/null || true
}
trap cleanup EXIT

PYTHONDONTWRITEBYTECODE=1 python3 -u "$HERE/bridge.py" $PORT \
	>"$E/bridge.log" 2>&1 &
BRIDGE=$!
Xephyr "$XDISPLAY" -screen 1100x860 -ac -nolisten tcp >"$E/xephyr.log" 2>&1 &
XSERVER=$!
sleep 2
DISPLAY=$XDISPLAY "$AMIBERRY" -G --config "$E/test.uae" \
	>"$E/amiberry.log" 2>&1 &

for _ in $(seq 100) ; do
	[ ! -f "$W/out/done" ] || break
	sleep 3
done
DISPLAY=$XDISPLAY import -window root "$E/screen.png" 2>/dev/null || true
[ -f "$W/out/done" ] || { echo "timed out; see $E" ; exit 1 ; }

echo "== A314PicTest"
cat "$W/out/tool.txt"
echo "== datatypes"
cat "$W/out/dt.txt"
echo "== pixels"
PYTHONDONTWRITEBYTECODE=1 python3 "$HERE/compare.py" "$W/test" "$W/out"
echo "== memory in use after 4 and after 24 more loads"
grep -E '^(chip|fast)' "$W/out/avail1.txt"
grep -E '^(chip|fast)' "$W/out/avail2.txt"
echo "== A314 memory at each connect"
grep connect "$W/out/fake.log" | sort | uniq -c
used() { awk '/^(chip|fast)/ { print $1, $3 }' "$1" ; }
[ "$(used "$W/out/avail1.txt")" = "$(used "$W/out/avail2.txt")" ] ||
	{ echo "FAIL: memory was lost" ; exit 1 ; }
echo "PASS"
