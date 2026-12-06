#!/usr/bin/env python3
"""Refuses a firmware file that contains any password from the node settings files.

The firmware is published for download, so a password inside it would be
handed to anyone in the network. Names the file and the key, never the value.

    tools/check_secrets.py firmware/inverter-node/build/voltronic_node.bin nodes/*.csv
"""
import csv
import sys

SECRET_KEYS = ('wifi_password', 'mqtt_password')


def secrets(path):
    with open(path, newline='') as f:
        rows = csv.DictReader(line for line in f if not line.startswith('#'))
        for row in rows:
            if row['key'] in SECRET_KEYS and row['value']:
                yield row['key'], row['value'].encode()


def main(firmware, settings_files):
    image = open(firmware, 'rb').read()
    found = [(path, key) for path in settings_files
             for key, value in secrets(path) if value in image]
    for path, key in found:
        print(f'{firmware} contains {key} from {path}: not published', file=sys.stderr)
    return 1 if found else 0


if __name__ == '__main__':
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1], sys.argv[2:]))
