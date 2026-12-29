"""Read the profile-specific timetable CSV files without relying on database imports."""
import csv
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FILES = {"n": ROOT / "timetable" / "n_timetable.csv", "m": ROOT / "timetable" / "m_timetable.csv"}
DAYS = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"]


def load(profile: str) -> list[dict]:
    key = profile.lower()
    if key not in FILES:
        raise ValueError("profile must be n or m")
    path = FILES[key]
    if not path.exists():
        return []
    with path.open(newline="", encoding="utf-8-sig") as f:
        rows = list(csv.DictReader(f))
    result = []
    for row in rows:
        day = row.get("day", "").strip().title()
        start, end = row.get("start_24h", "").strip(), row.get("end_24h", "").strip()
        if day not in DAYS or not start or not end:
            continue
        result.append({
            "profile": key.upper(), "term": row.get("term", ""),
            "weekday": DAYS.index(day), "day": day,
            "start_time": start, "end_time": end,
            "course_code": row.get("course_code", "").strip(),
            "kind": row.get("section_type", "").strip(),
            "section_code": row.get("section_code", "").strip(),
            "delivery": row.get("delivery", "").strip(),
            "location": row.get("location", "").strip(),
            "alternating_weeks": row.get("alternating_weeks", "").strip().lower() == "true",
            "notes": row.get("notes", "").strip(),
        })
    return sorted(result, key=lambda x: (x["weekday"], x["start_time"], x["end_time"]))


def class_at(profile: str, day: str, time: str) -> dict | None:
    matches = [r for r in load(profile) if r["day"].lower() == day.lower()
               and r["start_time"] <= time < r["end_time"]]
    return matches[0] if matches else None
