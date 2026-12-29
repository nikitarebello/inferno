from datetime import datetime, timedelta

from . import db, services
from .connectors import apple_cal
from .errors import AppError


def class_blocks(at: datetime) -> tuple[dict | None, dict | None]:
    """(class in progress, next class within 14 days), honouring term start/end dates."""
    rows = db.query("SELECT b.*, c.code, c.name FROM schedule_blocks b JOIN courses c ON c.id=b.course_id")
    current, upcoming = None, []
    for offset in range(15):
        day = at.date() + timedelta(days=offset)
        for r in rows:
            if r["weekday"] != day.weekday():
                continue
            if (r["start_date"] and day.isoformat() < r["start_date"]) or \
               (r["end_date"] and day.isoformat() > r["end_date"]):
                continue
            start = datetime.fromisoformat(f"{day}T{r['start_time']}").replace(tzinfo=at.tzinfo)
            end = datetime.fromisoformat(f"{day}T{r['end_time']}").replace(tzinfo=at.tzinfo)
            block = {"course": r["code"], "name": r["name"], "kind": r["kind"], "location": r["location"],
                     "start": start.isoformat(timespec="seconds"), "end": end.isoformat(timespec="seconds")}
            if start <= at < end:
                current = block
            elif start > at:
                upcoming.append((start, block))
        if upcoming:
            break
    return current, min(upcoming, key=lambda x: x[0])[1] if upcoming else None


def build_now_snapshot() -> dict:
    at = db.now()
    current, nxt = class_blocks(at)
    try:
        calendar = {"ok": True, "events": apple_cal.list_upcoming_events(24)}
    except AppError as exc:
        calendar = {"ok": False, "error": exc.code, "message": exc.message, "events": []}
    for block in (current, nxt):
        if block:
            block["open_tasks"] = services.list_tasks(block["course"])[:5]
    location = db.query("SELECT zone,lat,lon,updated_at FROM location_state WHERE id=1")
    return {
        "now": at.isoformat(timespec="seconds"),
        "weekday": at.strftime("%A"),
        "current_class": current,
        "next_class": nxt,
        "location": location[0] if location else None,
        "calendar": calendar,
        "tasks": services.list_tasks()[:15],
        "pending_approvals": db.query("SELECT COUNT(*) n FROM pending_approvals WHERE status='pending'")[0]["n"],
    }
