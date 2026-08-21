#!/usr/bin/env python3
"""Keep owner-data installation usable on handhelds without an extractor UI."""

from pathlib import Path


source = (
    Path(__file__).resolve().parents[1] / "nxextract" / "run-extractor.sh"
).read_text(encoding="utf-8")

if "--ui none" not in source or "--require-ui" in source:
    raise SystemExit(
        "zombievilleusa extractor contract: FAIL headless runner is not enforced"
    )

print("zombievilleusa extractor contract: PASS headless owner-data install")
