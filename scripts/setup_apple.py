#!/usr/bin/env python3
"""Store the iCloud app-specific password, check the login, and pick the calendar to write to."""
import getpass
import json
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from app.config import ROOT, get_settings  # noqa: E402
from app.connectors import apple_cal  # noqa: E402
from app.errors import AppError  # noqa: E402


def main() -> None:
    s = get_settings()
    apple_id = input("Apple ID email: ").strip()
    password = getpass.getpass("App-specific password (xxxx-xxxx-xxxx-xxxx): ").strip()
    s.apple_credentials_file.parent.mkdir(parents=True, exist_ok=True)
    fd = os.open(s.apple_credentials_file, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump({"apple_id": apple_id, "app_password": password}, f)
    s.apple_token_file.unlink(missing_ok=True)
    try:
        names = [n for n, _ in apple_cal._calendars()]
    except (AppError, Exception) as exc:
        sys.exit(f"Login failed: {type(exc).__name__}: {exc}")
    for i, name in enumerate(names, 1):
        print(f"  {i}. {name}")
    choice = names[int(input("Number of the calendar inferno should write to: ")) - 1]
    env = ROOT / ".env"
    text = env.read_text()
    line = f"APPLE_CALENDAR_ID={choice}"
    if re.search(r"^APPLE_CALENDAR_ID=.*$", text, flags=re.M):
        text = re.sub(r"^APPLE_CALENDAR_ID=.*$", lambda _: line, text, flags=re.M)
    else:
        text += line + "\n"
    env.write_text(text)
    print(f"Saved. Writing to: {choice}\nRestart: sudo systemctl restart hp-context-server hp-context-device")


if __name__ == "__main__":
    main()
