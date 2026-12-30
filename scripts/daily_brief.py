#!/usr/bin/env python3
"""Generate and cache the morning Brain brief for both isolated profiles."""
import json
import logging

from app import brain, db

logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")

if __name__ == "__main__":
    db.init_db()
    for profile in ("n", "m"):
        try:
            brief = brain.daily_brief(profile, refresh=True)
            logging.info("Generated %s Brain brief: %d papers", profile.upper(), len(brief["papers"]))
        except Exception:
            logging.exception("Could not generate %s Brain brief", profile.upper())
