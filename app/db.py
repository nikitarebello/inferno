import json
import sqlite3
from contextlib import contextmanager
from datetime import datetime

from .config import get_settings

SCHEMA = """
CREATE TABLE IF NOT EXISTS courses(
  id INTEGER PRIMARY KEY, code TEXT NOT NULL UNIQUE COLLATE NOCASE, name TEXT NOT NULL DEFAULT '');
CREATE TABLE IF NOT EXISTS schedule_blocks(
  id INTEGER PRIMARY KEY, course_id INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
  weekday INTEGER NOT NULL CHECK(weekday BETWEEN 0 AND 6),
  start_time TEXT NOT NULL, end_time TEXT NOT NULL,
  location TEXT NOT NULL DEFAULT '', kind TEXT NOT NULL DEFAULT 'LEC',
  start_date TEXT, end_date TEXT,
  UNIQUE(course_id, weekday, start_time, kind, start_date));
CREATE TABLE IF NOT EXISTS course_notes(
  id INTEGER PRIMARY KEY, course_id INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
  body TEXT NOT NULL, created_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS tasks(
  id INTEGER PRIMARY KEY, course_id INTEGER REFERENCES courses(id) ON DELETE SET NULL,
  title TEXT NOT NULL, details TEXT NOT NULL DEFAULT '', due_at TEXT,
  done_at TEXT, created_at TEXT NOT NULL, external_uid TEXT UNIQUE);
CREATE TABLE IF NOT EXISTS location_state(
  id INTEGER PRIMARY KEY CHECK(id=1), zone TEXT, lat REAL, lon REAL, updated_at TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS action_log(
  id INTEGER PRIMARY KEY, ts TEXT NOT NULL, actor TEXT NOT NULL, action TEXT NOT NULL,
  payload_json TEXT NOT NULL, result_json TEXT NOT NULL);
CREATE TABLE IF NOT EXISTS pending_approvals(
  id INTEGER PRIMARY KEY, action TEXT NOT NULL, payload_json TEXT NOT NULL,
  reason TEXT NOT NULL DEFAULT '', status TEXT NOT NULL DEFAULT 'pending',
  created_at TEXT NOT NULL, decided_at TEXT, undo_json TEXT);
CREATE TABLE IF NOT EXISTS ai_history(
  id INTEGER PRIMARY KEY, ts TEXT NOT NULL, prompt TEXT NOT NULL, answer TEXT NOT NULL,
  model TEXT NOT NULL);
"""



BRAIN_SCHEMA = """
CREATE TABLE IF NOT EXISTS brain_items(
 id INTEGER PRIMARY KEY, profile TEXT NOT NULL CHECK(profile IN ('n','m')),
 kind TEXT NOT NULL CHECK(kind IN ('memory','project','interest','goal')),
 title TEXT NOT NULL, body TEXT NOT NULL DEFAULT '', status TEXT NOT NULL DEFAULT 'active',
 created_at TEXT NOT NULL, updated_at TEXT NOT NULL);
CREATE INDEX IF NOT EXISTS idx_brain_items_profile ON brain_items(profile,kind,status);
CREATE TABLE IF NOT EXISTS brain_papers(
 id INTEGER PRIMARY KEY, profile TEXT NOT NULL CHECK(profile IN ('n','m')),
 source_id TEXT NOT NULL, title TEXT NOT NULL, authors TEXT NOT NULL DEFAULT '',
 summary TEXT NOT NULL DEFAULT '', url TEXT NOT NULL, published_at TEXT NOT NULL DEFAULT '',
 category TEXT NOT NULL DEFAULT '', status TEXT NOT NULL DEFAULT 'saved',
 added_at TEXT NOT NULL, UNIQUE(profile,source_id));
CREATE INDEX IF NOT EXISTS idx_brain_papers_profile ON brain_papers(profile,status);
CREATE TABLE IF NOT EXISTS brain_research(
 id INTEGER PRIMARY KEY, profile TEXT NOT NULL CHECK(profile IN ('n','m')),
 source_id TEXT NOT NULL, title TEXT NOT NULL, authors TEXT NOT NULL DEFAULT '',
 abstract TEXT NOT NULL DEFAULT '', url TEXT NOT NULL, pdf_url TEXT NOT NULL DEFAULT '',
 published_at TEXT NOT NULL DEFAULT '', categories TEXT NOT NULL DEFAULT '',
 topic TEXT NOT NULL DEFAULT '', relevance_score INTEGER NOT NULL DEFAULT 0,
 matched_interests_json TEXT NOT NULL DEFAULT '[]', status TEXT NOT NULL DEFAULT 'discovered',
 analysis_json TEXT, discovered_at TEXT NOT NULL, analyzed_at TEXT,
 UNIQUE(profile,source_id));
CREATE INDEX IF NOT EXISTS idx_brain_research_profile_score
 ON brain_research(profile,relevance_score,published_at);
CREATE TABLE IF NOT EXISTS brain_briefs(
 id INTEGER PRIMARY KEY, profile TEXT NOT NULL CHECK(profile IN ('n','m')),
 brief_date TEXT NOT NULL, content_json TEXT NOT NULL, created_at TEXT NOT NULL,
 UNIQUE(profile,brief_date));
"""


def now() -> datetime:
    return datetime.now(get_settings().tz)


def now_iso() -> str:
    return now().isoformat(timespec="seconds")


@contextmanager
def get_conn():
    conn = sqlite3.connect(get_settings().db_path, timeout=10)
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA foreign_keys=ON")
    try:
        with conn:  # commits on success, rolls back on error
            yield conn
    finally:
        conn.close()


def init_db() -> None:
    with get_conn() as c:
        c.execute("PRAGMA journal_mode=WAL")
        c.executescript(SCHEMA)
        c.executescript(BRAIN_SCHEMA)
        task_columns = {row[1] for row in c.execute("PRAGMA table_info(tasks)")}
        if "profile" not in task_columns:
            c.execute("ALTER TABLE tasks ADD COLUMN profile TEXT NOT NULL DEFAULT 'n'")
        c.execute("CREATE INDEX IF NOT EXISTS idx_tasks_profile_done ON tasks(profile,done_at)")
        history_columns = {row[1] for row in c.execute("PRAGMA table_info(ai_history)")}
        if "profile" not in history_columns:
            c.execute("ALTER TABLE ai_history ADD COLUMN profile TEXT NOT NULL DEFAULT 'legacy'")

def query(sql: str, args: tuple = ()) -> list[dict]:
    with get_conn() as c:
        return [dict(r) for r in c.execute(sql, args)]


def execute(sql: str, args: tuple = ()) -> int:
    with get_conn() as c:
        return c.execute(sql, args).lastrowid


def log_action(action: str, payload, result, actor: str = "api") -> None:
    execute(
        "INSERT INTO action_log(ts,actor,action,payload_json,result_json) VALUES(?,?,?,?,?)",
        (now_iso(), actor, action, json.dumps(payload, default=str), json.dumps(result, default=str)),
    )
