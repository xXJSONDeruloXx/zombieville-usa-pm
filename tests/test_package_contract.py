#!/usr/bin/env python3
"""Ensure the package manifest carries the managed compatibility payload."""

import hashlib
import json
from pathlib import Path


root = Path(__file__).resolve().parents[1]
manifest = json.loads((root / "nxrelease.json").read_text(encoding="utf-8"))
entries = manifest.get("files", [])
managed = [
    entry
    for entry in entries
    if entry.get("source") == "managed"
    and entry.get("target") == "zombievilleusa/managed"
]
if len(managed) != 1:
    raise SystemExit("zombievilleusa package contract: FAIL managed payload entry")

assembly = root / "managed" / "Assembly-UnityScript.dll"
if not assembly.is_file():
    raise SystemExit("zombievilleusa package contract: FAIL managed assembly missing")
if hashlib.sha256(assembly.read_bytes()).hexdigest() != (
    "8cf7f9235f81e438fd6eb3e0c8cf4f79ca7c3240f5b6533bf5afd1cb0cdfd0bf"
):
    raise SystemExit("zombievilleusa package contract: FAIL managed assembly hash")

print("zombievilleusa package contract: PASS managed compatibility payload")
