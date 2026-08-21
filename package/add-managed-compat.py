#!/usr/bin/env python3
"""Keep the APK-specific managed compatibility directory in generated packages."""

from pathlib import Path
import json
import sys


manifest_path = Path(sys.argv[1])
manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
files = manifest.get("files")
if not isinstance(files, list):
    raise SystemExit("manifest files must be a list")

files[:] = [
    entry
    for entry in files
    if entry.get("source") != "managed"
    and entry.get("target") != "zombievilleusa/managed"
]
files.append(
    {
        "kind": "payload",
        "source": "managed",
        "target": "zombievilleusa/managed",
    }
)
manifest_path.write_text(
    json.dumps(manifest, indent=2, sort_keys=False) + "\n", encoding="utf-8"
)
