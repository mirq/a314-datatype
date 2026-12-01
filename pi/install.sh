#!/usr/bin/env bash
# Installs the a314pic service on a Pi that already runs a314 (for example one
# set up by tfpi). Safe to run again, for instance after an a314 update has
# rewritten /opt/a314 or its configuration.
#
#   sudo ./install.sh            install and restart a314d
#   sudo ./install.sh --no-restart

set -e

PREFIX=${A314_PREFIX:-/opt/a314}
CONF=${A314D_CONF:-/etc/opt/a314/a314d.conf}
HERE=$(dirname "$(readlink -f "$0")")

if [ "$(id -u)" != 0 ] && [ -z "$A314_PREFIX" ] ; then
	echo "Please run with sudo (sudo ./install.sh)"
	exit 1
fi

if [ ! -f "$PREFIX/a314d.py" ] || [ ! -f "$CONF" ] ; then
	echo "a314 is not installed: $PREFIX/a314d.py or $CONF is missing"
	exit 1
fi

for f in a314pic.py a314pic_protocol.py a314pic_render.py a314pic_bands.py \
		a314pic_paths.py ; do
	install -m644 "$HERE/$f" "$PREFIX"
done

if [ -x "$PREFIX/venv/bin/pip" ] ; then
	"$PREFIX/venv/bin/pip" install Pillow numpy
	# Compression is optional.
	"$PREFIX/venv/bin/pip" install lz4 ||
		echo "lz4 could not be installed; bands will be sent uncompressed"
else
	echo "No virtual environment in $PREFIX/venv: install Pillow, numpy and lz4"
fi

if ! grep -q '^a314pic[[:space:]]' "$CONF" ; then
	# The file may lack a final newline.
	[ -z "$(tail -c1 "$CONF")" ] || echo >> "$CONF"
	printf 'a314pic\t\t%s/venv/bin/python3\t%s/a314pic.py\n' \
		"$PREFIX" "$PREFIX" >> "$CONF"
	echo "Registered a314pic in $CONF"
fi

if [ "$1" != "--no-restart" ] ; then
	# a314d reads its configuration at start. The Amiga loses its a314
	# connections for a moment.
	systemctl restart a314d
	echo "a314d restarted"
fi
