#!/usr/bin/env python3
"""Command line client. Reads the token from .env."""
import argparse
import csv
import json
import sys
from pathlib import Path

import httpx
from dotenv import dotenv_values

ENV = dotenv_values(Path(__file__).resolve().parent.parent / ".env")


def call(method: str, path: str, **kw):
    try:
        r = httpx.request(method, "http://127.0.0.1:8000" + path, timeout=120,
                          headers={"Authorization": f"Bearer {ENV.get('API_BEARER_TOKEN', '')}"}, **kw)
    except httpx.HTTPError:
        sys.exit("Server not reachable: sudo systemctl status hp-context-server")
    if r.status_code >= 400:
        sys.exit(f"{r.status_code}: {r.json().get('message', r.text)}")
    return r.json()


def main() -> None:
    p = argparse.ArgumentParser(prog="inf")
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("now")
    t = sub.add_parser("todo")
    t.add_argument("course", nargs="?")
    a = sub.add_parser("add")
    a.add_argument("title")
    a.add_argument("-c", "--course")
    a.add_argument("-d", "--due", help="2027-01-20T23:59")
    sub.add_parser("done").add_argument("id", type=int)
    n = sub.add_parser("note")
    n.add_argument("course")
    n.add_argument("text")
    sub.add_parser("course").add_argument("code")
    q = sub.add_parser("ask")
    q.add_argument("prompt")
    q.add_argument("--deep", action="store_true")
    sub.add_parser("approvals")
    sub.add_parser("approve").add_argument("id", type=int)
    sub.add_parser("reject").add_argument("id", type=int)
    sub.add_parser("undo").add_argument("id", type=int)
    sub.add_parser("timetable").add_argument("csv_file")
    sub.add_parser("quercus")
    x = p.parse_args()

    if x.cmd == "now":
        out = call("GET", "/now")
    elif x.cmd == "todo":
        out = call("GET", "/tasks", params={"course": x.course} if x.course else {})
    elif x.cmd == "add":
        out = call("POST", "/tasks", json={"title": x.title, "course_code": x.course, "due_iso": x.due})
    elif x.cmd == "done":
        out = call("POST", f"/tasks/{x.id}/done")
    elif x.cmd == "note":
        out = call("POST", f"/courses/{x.course}/notes", json={"body": x.text})
    elif x.cmd == "course":
        out = call("GET", f"/courses/{x.code}")
    elif x.cmd == "ask":
        print(call("POST", "/ask", json={"prompt": x.prompt, "route": "deep" if x.deep else "fast"})["answer"])
        return
    elif x.cmd == "approvals":
        out = call("GET", "/approvals")
    elif x.cmd in ("approve", "reject"):
        out = call("POST", f"/approvals/{x.id}/decide", json={"approve": x.cmd == "approve"})
    elif x.cmd == "undo":
        out = call("POST", f"/approvals/{x.id}/undo")
    elif x.cmd == "quercus":
        out = call("POST", "/tasks/import-quercus")
    else:
        with open(x.csv_file, newline="", encoding="utf-8-sig") as f:
            rows = list(csv.DictReader(f))
        for row in rows:
            call("POST", "/courses", json={"code": row["code"], "name": row["name"]})
            call("POST", "/schedule", json={
                "course_code": row["code"], "weekday": row["weekday"].lower()[:3],
                "start_time": row["start"], "end_time": row["end"], "location": row["location"],
                "kind": row["kind"], "start_date": row["start_date"] or None, "end_date": row["end_date"] or None})
        out = {"loaded_blocks": len(rows)}
    print(json.dumps(out, indent=2))


if __name__ == "__main__":
    main()
