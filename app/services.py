"""Courses, tasks, notes, approvals and the Quercus feed; shared by the API and the agent."""
import json

import httpx
import icalendar

from . import db
from .config import get_settings
from .connectors import apple_cal
from .errors import AppError

WEEKDAYS = ["mon", "tue", "wed", "thu", "fri", "sat", "sun"]


def course_id(code: str) -> int:
    rows = db.query("SELECT id FROM courses WHERE code=?", (code.strip(),))
    if not rows:
        known = [r["code"] for r in db.query("SELECT code FROM courses ORDER BY code")]
        raise AppError(404, "unknown_course", f"No course {code!r}. Known courses: {known}")
    return rows[0]["id"]


def add_course(code: str, name: str = "") -> dict:
    db.execute("INSERT INTO courses(code,name) VALUES(?,?) ON CONFLICT(code) DO UPDATE SET name=excluded.name",
               (code.strip().upper(), name.strip()))
    return db.query("SELECT * FROM courses WHERE code=?", (code.strip(),))[0]


def add_task(title: str, course_code: str | None = None, due_iso: str | None = None,
             details: str = "", actor: str = "api", profile: str = "n") -> dict:
    cid = course_id(course_code) if course_code else None
    due = apple_cal.parse_dt(due_iso).isoformat(timespec="seconds") if due_iso else None
    tid = db.execute("INSERT INTO tasks(course_id,title,details,due_at,created_at,profile) VALUES(?,?,?,?,?,?)",
                     (cid, title.strip(), details, due, db.now_iso(), profile))
    db.log_action("add_task", {"title": title, "course": course_code, "due": due, "profile": profile}, {"id": tid}, actor)
    return {"id": tid, "title": title.strip(), "course": course_code, "due_at": due}


def list_tasks(course_code: str | None = None, include_done: bool = False, profile: str = "n") -> list[dict]:
    where, args = ["t.profile=?"], [profile]
    if not include_done:
        where.append("t.done_at IS NULL")
    if course_code:
        where.append("t.course_id=?")
        args.append(course_id(course_code))
    sql = ("SELECT t.id,t.title,t.details,t.due_at,t.done_at,c.code AS course FROM tasks t "
           "LEFT JOIN courses c ON c.id=t.course_id")
    if where:
        sql += " WHERE " + " AND ".join(where)
    return db.query(sql + " ORDER BY t.due_at IS NULL, t.due_at, t.id LIMIT 200", tuple(args))


def complete_task(task_id: int, actor: str = "api", profile: str = "n") -> dict:
    with db.get_conn() as c:
        changed = c.execute("UPDATE tasks SET done_at=? WHERE id=? AND profile=? AND done_at IS NULL",
                            (db.now_iso(), task_id, profile)).rowcount
    if not changed:
        raise AppError(404, "task_not_found", f"No open task with id {task_id} in profile {profile}")
    db.log_action("complete_task", {"id": task_id}, {"ok": True}, actor)
    return {"ok": True, "id": task_id}


def add_note(course_code: str, body: str, actor: str = "api") -> dict:
    nid = db.execute("INSERT INTO course_notes(course_id,body,created_at) VALUES(?,?,?)",
                     (course_id(course_code), body.strip(), db.now_iso()))
    db.log_action("add_note", {"course": course_code, "body": body}, {"id": nid}, actor)
    return {"id": nid, "course": course_code, "body": body.strip()}


def course_summary(course_code: str, profile: str = "n") -> dict:
    cid = course_id(course_code)
    return {
        "course": db.query("SELECT * FROM courses WHERE id=?", (cid,))[0],
        "open_tasks": list_tasks(course_code, profile=profile),
        "recently_done": db.query("SELECT title,done_at FROM tasks WHERE course_id=? AND profile=? AND done_at IS NOT NULL "
                                  "ORDER BY done_at DESC LIMIT 5", (cid, profile)),
        "notes": db.query("SELECT body,created_at FROM course_notes WHERE course_id=? "
                          "ORDER BY id DESC LIMIT 20", (cid,)),
        "weekly_blocks": db.query("SELECT weekday,start_time,end_time,kind,location FROM schedule_blocks "
                                  "WHERE course_id=? ORDER BY weekday,start_time", (cid,)),
    }


def import_quercus(actor: str = "api") -> dict:
    """On demand only: pull assignment due dates from the Quercus calendar feed into tasks."""
    url = get_settings().quercus_ics_url
    if not url:
        raise AppError(503, "quercus_not_configured", "Set QUERCUS_ICS_URL in .env")
    try:
        r = httpx.get(url.replace("webcal://", "https://"), timeout=30, follow_redirects=True)
        r.raise_for_status()
        cal = icalendar.Calendar.from_ical(r.content)
    except (httpx.HTTPError, ValueError) as exc:
        # never echo the URL: it contains a private token
        raise AppError(502, "quercus_unavailable", f"Could not read the feed: {type(exc).__name__}")
    courses = db.query("SELECT id,code FROM courses")
    added = updated = 0
    for ev in cal.walk("VEVENT"):
        uid = str(ev.get("uid", ""))
        if "assignment" not in uid.lower() or "dtstart" not in ev:
            continue
        due = ev.decoded("dtstart")
        if hasattr(due, "hour"):
            due = due.astimezone(get_settings().tz).isoformat(timespec="seconds")
        else:
            due = apple_cal.parse_dt(f"{due.isoformat()}T23:59:00").isoformat(timespec="seconds")
        if due < db.now_iso()[:10]:
            continue
        summary = str(ev.get("summary", "Assignment"))
        cid = next((c["id"] for c in courses if c["code"].lower()[:6] in summary.lower()), None)
        title = summary.split(" [")[0].strip()
        if db.query("SELECT 1 FROM tasks WHERE external_uid=?", (uid,)):
            db.execute("UPDATE tasks SET title=?,due_at=?,course_id=? WHERE external_uid=?", (title, due, cid, uid))
            updated += 1
        else:
            db.execute("INSERT INTO tasks(course_id,title,due_at,created_at,external_uid) VALUES(?,?,?,?,?)",
                       (cid, title, due, db.now_iso(), uid))
            added += 1
    result = {"added": added, "updated": updated}
    db.log_action("import_quercus", {}, result, actor)
    return result


def add_calendar_event(title, start_iso, end_iso, description="", actor="api") -> dict:
    payload = {"title": title, "start_iso": start_iso, "end_iso": end_iso, "description": description}
    try:
        event = apple_cal.create_event(**payload)
    except AppError as exc:
        db.log_action("add_calendar_event", payload, {"error": exc.message}, actor)
        raise
    db.log_action("add_calendar_event", payload, event, actor)
    return event


def propose_delete(event_id: str, reason: str, actor: str = "agent") -> dict:
    ev = apple_cal.get_event(event_id)
    payload = {"event_id": event_id, "title": ev["title"], "start": ev["start"],
               "deletes_all_repeats": ev["recurring"]}
    aid = db.execute("INSERT INTO pending_approvals(action,payload_json,reason,created_at) VALUES(?,?,?,?)",
                     ("delete_event", json.dumps(payload), reason, db.now_iso()))
    db.log_action("propose_delete", payload, {"approval_id": aid}, actor)
    return {"approval_id": aid, "status": "pending", **payload}


def list_approvals(status: str = "pending") -> list[dict]:
    rows = db.query("SELECT * FROM pending_approvals WHERE status=? ORDER BY id DESC LIMIT 100", (status,))
    for r in rows:
        r["payload"] = json.loads(r.pop("payload_json"))
        r.pop("undo_json")
    return rows


def _claim(approval_id: int, old: str, new: str) -> dict:
    """Atomic status change, so two requests cannot both act on one approval."""
    with db.get_conn() as c:
        changed = c.execute("UPDATE pending_approvals SET status=?, decided_at=? WHERE id=? AND status=?",
                            (new, db.now_iso(), approval_id, old)).rowcount
        row = c.execute("SELECT * FROM pending_approvals WHERE id=?", (approval_id,)).fetchone()
    if row is None:
        raise AppError(404, "approval_not_found", f"No approval {approval_id}")
    if not changed:
        raise AppError(409, "approval_state", f"Approval {approval_id} is {row['status']}, not {old}")
    return dict(row)


def decide(approval_id: int, approve: bool) -> dict:
    if not approve:
        _claim(approval_id, "pending", "rejected")
        db.log_action("decide", {"approval_id": approval_id, "approve": False}, {"status": "rejected"})
        return {"approval_id": approval_id, "status": "rejected"}
    row = _claim(approval_id, "pending", "executing")
    payload = json.loads(row["payload_json"])
    try:
        previous = apple_cal.delete_event(payload["event_id"])
    except AppError as exc:
        status = "failed" if exc.status == 404 else "pending"
        db.execute("UPDATE pending_approvals SET status=? WHERE id=?", (status, approval_id))
        db.log_action("decide", {"approval_id": approval_id, "approve": True}, {"error": exc.message})
        raise
    db.execute("UPDATE pending_approvals SET status='approved', undo_json=? WHERE id=?",
               (json.dumps(previous), approval_id))
    db.log_action("delete_calendar_event", payload, {"approval_id": approval_id, "previous": previous})
    return {"approval_id": approval_id, "status": "approved", "deleted": previous["title"]}


def undo(approval_id: int) -> dict:
    row = _claim(approval_id, "approved", "undoing")
    try:
        apple_cal.restore_event(json.loads(row["undo_json"]))
    except AppError:
        db.execute("UPDATE pending_approvals SET status='approved' WHERE id=?", (approval_id,))
        raise
    db.execute("UPDATE pending_approvals SET status='undone' WHERE id=?", (approval_id,))
    db.log_action("undo_delete", {"approval_id": approval_id}, {"status": "undone"})
    return {"approval_id": approval_id, "status": "undone"}
