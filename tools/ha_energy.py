"""Puts the energy dashboard's settings into Home Assistant's own storage.

    python3 ha_energy.py energy.json /opt/homeassistant/config/.storage/energy

tools/ha_deploy.sh runs it on the server while Home Assistant is stopped, so that
Home Assistant reads the settings as it starts and does not write its old ones
over them. The storage file keeps its version fields, and its data keeps every
key the prefs do not name: the version fields tell Home Assistant its own fields
are there, and a newer one adds fields of its own only when the version is older.
The new file is written beside the old one and then put in its place, so an
interrupted run leaves the old settings whole, never a cut-off file.
"""

import json
import os
import shutil
import sys
import tempfile

prefs, storage = sys.argv[1:]
try:
    with open(storage, encoding="utf-8") as f:
        stored = json.load(f)
except FileNotFoundError:
    stored = {"version": 1, "minor_version": 1, "key": "energy"}
with open(prefs, encoding="utf-8") as f:
    stored["data"] = {**stored.get("data", {}), **json.load(f)}
fd, written = tempfile.mkstemp(dir=os.path.dirname(os.path.abspath(storage)), prefix=".energy.")
try:
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        json.dump(stored, f, indent=2)
        f.flush()
        os.fsync(f.fileno())
    if os.path.exists(storage):
        shutil.copymode(storage, written)
    else:
        os.chmod(written, 0o644)
    os.replace(written, storage)
except BaseException:
    os.unlink(written)
    raise
