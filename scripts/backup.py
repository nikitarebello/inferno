#!/usr/bin/env python3
"""Consistent SQLite copy (safe while the server runs); keeps the newest 14."""
import sqlite3
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from app.config import ROOT, get_settings  # noqa: E402
from app.db import now  # noqa: E402

out = ROOT / "backups"
out.mkdir(exist_ok=True)
src = sqlite3.connect(get_settings().db_path)
dst = sqlite3.connect(out / f"inferno-{now():%Y%m%d-%H%M}.db")
with dst:
    src.backup(dst)
src.close()
dst.close()
for old in sorted(out.glob("inferno-*.db"))[:-14]:
    old.unlink()
