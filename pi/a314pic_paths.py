"""Maps an AmigaDOS path on an a314fs volume to the file on the Pi."""

import json
import os

A314FS_CONF = '/etc/opt/a314/a314fs.conf'


def load_volumes(conf=A314FS_CONF):
    """{lower case device or volume name: directory}."""
    try:
        with open(conf, encoding='utf-8') as f:
            devices = json.load(f)['devices']
        volumes = {}
        for device, entry in devices.items():
            volumes[device.lower()] = entry['path']
            volumes[entry['volume'].lower()] = entry['path']
        return volumes
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return {}


def _find_entry(directory, name):
    try:
        entries = os.listdir(directory)
    except OSError:
        return None
    if name in entries:
        return name
    lowered = name.lower()
    for entry in sorted(entries):
        if entry.lower() == lowered:
            return entry
    return None


def resolve(amiga_path, volumes):
    """The Pi path of a regular file, or None. Never leaves the volume.

    Names a314fs shows under a stand-in are not resolved; the Amiga uploads
    such a file instead.
    """
    volume, colon, rest = amiga_path.partition(':')
    root = volumes.get(volume.lower())
    if not colon or root is None or '\0' in rest:
        return None
    path = root
    for name in rest.split('/'):
        if name in ('', '.', '..'):
            return None
        entry = _find_entry(path, name)
        if entry is None:
            return None
        path = os.path.join(path, entry)
    real_root = os.path.realpath(root)
    real = os.path.realpath(path)
    if os.path.commonpath([real_root, real]) != real_root:
        return None
    return real if os.path.isfile(real) else None
