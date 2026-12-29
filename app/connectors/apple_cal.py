"""Apple/iCloud Calendar over CalDAV, authenticated with an app-specific password."""
import json
import threading
import time
import uuid
from datetime import date, datetime, timedelta

import caldav
import icalendar
import recurring_ical_events

from ..config import get_settings
from ..db import now
from ..errors import AppError

_lock = threading.RLock()
_cache: dict = {"calendars": None, "events": {}}
CACHE_SECONDS = 60


def reset_cache() -> None:
    with _lock:
        _cache["calendars"] = None
        _cache["events"] = {}


def parse_dt(value: str) -> datetime:
    """ISO 8601; a value without an offset is read as local time."""
    try:
        dt = datetime.fromisoformat(value)
    except (TypeError, ValueError):
        raise AppError(422, "bad_datetime", f"Not an ISO 8601 datetime: {value!r}")
    tz = get_settings().tz
    return dt.replace(tzinfo=tz) if dt.tzinfo is None else dt.astimezone(tz)


def _credentials() -> dict:
    path = get_settings().apple_credentials_file
    try:
        data = json.loads(path.read_text())
        return {"username": data["apple_id"], "password": data["app_password"]}
    except (OSError, ValueError, KeyError):
        raise AppError(503, "calendar_not_configured",
                       f"Apple Calendar is not configured. Run scripts/setup_apple.py to create {path}")


def _calendars() -> list:
    """[(name, calendar)] for every calendar that can hold events."""
    with _lock:
        if _cache["calendars"] is None:
            s = get_settings()
            login = _credentials()
            found = []
            try:
                token = json.loads(s.apple_token_file.read_text())
                if token.get("server") == s.apple_caldav_url:
                    # iCloud serves each account from its own host, so the client must be built for that host
                    found = [(c["name"], caldav.DAVClient(url=c["url"], timeout=20, **login).calendar(url=c["url"]))
                             for c in token["calendars"]]
            except (OSError, ValueError, KeyError):
                pass
            if not found:
                client = caldav.DAVClient(url=s.apple_caldav_url, timeout=20, **login)
                for cal in client.principal().calendars():
                    try:
                        if "VEVENT" not in cal.get_supported_components():
                            continue
                    except Exception:
                        pass
                    found.append((str(cal.get_display_name() or cal.id), cal))
                s.apple_token_file.parent.mkdir(parents=True, exist_ok=True)
                s.apple_token_file.write_text(json.dumps({
                    "server": s.apple_caldav_url,
                    "calendars": [{"name": n, "url": str(c.url)} for n, c in found]}))
                s.apple_token_file.chmod(0o600)
            _cache["calendars"] = found
        return _cache["calendars"]


def _write_calendar():
    wanted = get_settings().apple_calendar_id.strip()
    if not wanted:
        raise AppError(503, "calendar_not_configured", "Set APPLE_CALENDAR_ID to the calendar to write to")
    for name, cal in _calendars():
        if wanted.lower() == name.lower() or wanted.rstrip("/") == str(cal.url).rstrip("/"):
            return cal
    raise AppError(503, "calendar_not_found",
                   f"No calendar called {wanted!r}. Available: {[n for n, _ in _calendars()]}")


def _wrap(exc: Exception) -> AppError:
    if isinstance(exc, AppError):
        return exc
    # drop cached URLs so a changed password or moved calendar is rediscovered
    reset_cache()
    get_settings().apple_token_file.unlink(missing_ok=True)
    return AppError(502, "calendar_unavailable", f"Calendar request failed: {type(exc).__name__}: {exc}")


def _event_dict(comp, calendar_name: str) -> dict:
    tz = get_settings().tz
    start = comp.decoded("dtstart")
    end = comp.decoded("dtend") if "dtend" in comp else start + comp.decoded("duration", timedelta(0))
    all_day = not isinstance(start, datetime)

    def iso(v: date) -> str:
        if isinstance(v, datetime):
            return (v.replace(tzinfo=tz) if v.tzinfo is None else v.astimezone(tz)).isoformat(timespec="seconds")
        return datetime(v.year, v.month, v.day, tzinfo=tz).isoformat(timespec="seconds")

    return {"id": str(comp.get("uid", "")), "title": str(comp.get("summary", "(no title)")),
            "start": iso(start), "end": iso(end), "all_day": all_day,
            "location": str(comp.get("location", "")), "description": str(comp.get("description", "")),
            "calendar": calendar_name}


def list_upcoming_events(hours_ahead: int = 24) -> list[dict]:
    hours_ahead = max(1, min(int(hours_ahead), 24 * 60))
    with _lock:
        hit = _cache["events"].get(hours_ahead)
        if hit and time.monotonic() - hit[0] < CACHE_SECONDS:
            return hit[1]
        start = now()
        end = start + timedelta(hours=hours_ahead)
        try:
            events = []
            for name, cal in _calendars():
                for obj in cal.search(start=start, end=end, event=True, expand=False):
                    ical = icalendar.Calendar.from_ical(obj.data)
                    for comp in recurring_ical_events.of(ical).between(start, end):
                        events.append(_event_dict(comp, name))
        except Exception as exc:
            raise _wrap(exc)
        events.sort(key=lambda e: e["start"])
        _cache["events"][hours_ahead] = (time.monotonic(), events)
        return events


def create_event(title: str, start_iso: str, end_iso: str, description: str = "", location: str = "") -> dict:
    start, end = parse_dt(start_iso), parse_dt(end_iso)
    if not title.strip():
        raise AppError(422, "bad_event", "title is empty")
    if end <= start:
        raise AppError(422, "bad_event", "end must be after start")
    ev = icalendar.Event()
    ev.add("uid", f"{uuid.uuid4()}@inferno")
    ev.add("dtstamp", datetime.now().astimezone())
    ev.add("summary", title.strip())
    ev.add("dtstart", start)
    ev.add("dtend", end)
    if description:
        ev.add("description", description)
    if location:
        ev.add("location", location)
    cal = icalendar.Calendar()
    cal.add("prodid", "-//inferno//EN")
    cal.add("version", "2.0")
    cal.add_component(ev)
    cal.add_missing_timezones()
    try:
        _write_calendar().add_event(cal.to_ical().decode())
    except Exception as exc:
        raise _wrap(exc)
    with _lock:
        _cache["events"] = {}
    return _event_dict(ev, get_settings().apple_calendar_id)


def _find(event_id: str):
    for name, cal in _calendars():
        try:
            return name, cal, cal.get_event_by_uid(event_id)
        except caldav.lib.error.NotFoundError:
            continue
    raise AppError(404, "event_not_found", f"No event with id {event_id}")


def _describe(name: str, obj) -> dict:
    ical = icalendar.Calendar.from_ical(obj.data)
    comps = list(ical.walk("VEVENT"))
    master = next((c for c in comps if "recurrence-id" not in c), comps[0])
    return {**_event_dict(master, name), "recurring": "rrule" in master, "ics": obj.data}


def get_event(event_id: str) -> dict:
    try:
        name, _, obj = _find(event_id)
        return _describe(name, obj)
    except Exception as exc:
        raise _wrap(exc)


def delete_event(event_id: str) -> dict:
    """Deletes the whole event (all repeats) and returns what was there, for undo."""
    try:
        name, _, obj = _find(event_id)
        previous = _describe(name, obj)
        obj.delete()
    except Exception as exc:
        raise _wrap(exc)
    with _lock:
        _cache["events"] = {}
    return previous


def restore_event(previous: dict) -> None:
    try:
        cal = next((c for n, c in _calendars() if n == previous["calendar"]), None) or _write_calendar()
        cal.add_event(previous["ics"])
    except Exception as exc:
        raise _wrap(exc)
    with _lock:
        _cache["events"] = {}
