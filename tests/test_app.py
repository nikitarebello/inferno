"""End to end against a real local CalDAV server (Radicale); only the model gateway is faked."""
import json
import socket
import subprocess
import sys
import time
from datetime import timedelta

import caldav
import httpx
import pytest
from fastapi.testclient import TestClient

API, DEV = "a" * 32, "d" * 32
H = {"Authorization": f"Bearer {API}"}
DH = {"Authorization": f"Bearer {DEV}"}


@pytest.fixture(scope="session")
def radicale(tmp_path_factory):
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    proc = subprocess.Popen(
        [sys.executable, "-m", "radicale", "--server-hosts", f"127.0.0.1:{port}", "--auth-type", "none",
         "--storage-filesystem-folder", str(tmp_path_factory.mktemp("cal"))],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    url = f"http://127.0.0.1:{port}"
    for _ in range(50):
        try:
            httpx.get(url)
            break
        except httpx.HTTPError:
            time.sleep(0.1)
    client = caldav.DAVClient(url=url, username="u", password="p")
    client.principal().make_calendar(name="School", cal_id="school")
    yield url
    proc.terminate()


@pytest.fixture
def env(tmp_path, monkeypatch, radicale):
    creds = tmp_path / "credentials.json"
    creds.write_text(json.dumps({"apple_id": "u", "app_password": "p"}))
    values = {"DB_PATH": tmp_path / "db" / "t.db", "API_BEARER_TOKEN": API, "DEVICE_TOKEN": DEV,
              "OPENROUTER_API_KEY": "test", "APPLE_CALENDAR_ID": "School", "APPLE_CREDENTIALS_FILE": creds,
              "APPLE_TOKEN_FILE": tmp_path / "token.json", "APPLE_CALDAV_URL": radicale,
              "QUERCUS_ICS_URL": "", "TIMEZONE": "America/Toronto"}
    for k, v in values.items():
        monkeypatch.setenv(k, str(v))
    from app.config import get_settings
    from app.connectors import apple_cal
    get_settings.cache_clear()
    apple_cal.reset_cache()
    yield creds
    get_settings.cache_clear()
    apple_cal.reset_cache()


@pytest.fixture
def client(env):
    from app.main import app
    with TestClient(app) as c:
        yield c


def later(hours):
    from app.db import now
    return (now() + timedelta(hours=hours)).replace(tzinfo=None, microsecond=0).isoformat()


def fake_llm(monkeypatch, *replies):
    from app.connectors import openrouter
    queue, seen = list(replies), []

    def chat(model, messages, tools=None):
        seen.append({"model": model, "messages": list(messages), "tools": tools})
        return queue.pop(0) if len(queue) > 1 else queue[0]
    monkeypatch.setattr(openrouter, "chat", chat)
    return seen


def call(name, **args):
    return {"role": "assistant", "content": None, "tool_calls": [
        {"id": "c1", "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}]}


def test_auth_and_health(client):
    assert client.get("/health").json()["status"] == "ok"
    assert client.get("/now").status_code == 401
    assert client.get("/now", headers=DH).status_code == 401
    assert client.get("/now", headers=H).status_code == 200


def test_missing_credentials_is_clean_json(client, env):
    env.unlink()
    r = client.get("/calendar/events", headers=H)
    assert r.status_code == 503 and r.json()["error"] == "calendar_not_configured"
    assert client.get("/now", headers=H).json()["calendar"]["ok"] is False


def test_missing_llm_key(client, monkeypatch):
    from app.config import get_settings
    monkeypatch.setenv("OPENROUTER_API_KEY", "")
    get_settings.cache_clear()
    r = client.post("/ask", headers=H, json={"prompt": "hi"})
    assert r.status_code == 503 and r.json()["error"] == "llm_not_configured"


def test_calendar_add_propose_delete_undo(client, monkeypatch):
    r = client.post("/calendar/add", headers=H,
                    json={"title": "Study group", "start_iso": later(2), "end_iso": later(3)})
    assert r.status_code == 201, r.text
    events = client.get("/calendar/events", headers=H).json()["events"]
    ev = next(e for e in events if e["title"] == "Study group")

    fake_llm(monkeypatch, call("propose_delete_calendar_event", event_id=ev["id"], reason="cancelled"),
             {"role": "assistant", "content": "Waiting for approval."})
    res = client.post("/ask", headers=H, json={"prompt": "cancel study group"}).json()
    aid = res["pending_approvals"][0]
    ids = lambda: [e["id"] for e in client.get("/calendar/events", headers=H).json()["events"]]
    assert ev["id"] in ids(), "proposal must not delete"

    decided = client.post(f"/approvals/{aid}/decide", headers=H, json={"approve": True})
    assert decided.status_code == 200, decided.text
    assert ev["id"] not in ids()
    again = client.post(f"/approvals/{aid}/decide", headers=H, json={"approve": True})
    assert again.status_code == 409
    assert client.post(f"/approvals/{aid}/undo", headers=H).status_code == 200
    assert ev["id"] in ids()


def test_reject_keeps_event(client):
    from app import services
    made = client.post("/calendar/add", headers=H,
                       json={"title": "Keep me", "start_iso": later(4), "end_iso": later(5)}).json()
    aid = services.propose_delete(made["id"], "test")["approval_id"]
    assert client.post(f"/approvals/{aid}/decide", headers=H, json={"approve": False}).json()["status"] == "rejected"
    assert made["id"] in [e["id"] for e in client.get("/calendar/events", headers=H).json()["events"]]


def test_classes_tasks_and_device_screen(client):
    from app.db import now
    day = ["mon", "tue", "wed", "thu", "fri", "sat", "sun"][(now() + timedelta(days=1)).weekday()]
    client.post("/courses", headers=H, json={"code": "ECE999", "name": "Test"})
    block = {"course_code": "ECE999", "weekday": day, "start_time": "09:00", "end_time": "10:00"}
    client.post("/schedule", headers=H, json=block)
    client.post("/schedule", headers=H, json=block)
    assert len(client.get("/schedule", headers=H).json()) == 1
    client.post("/tasks", headers=H, json={"title": "Lab 1 prelab", "course_code": "ece999"})
    snap = client.get("/now", headers=H).json()
    assert snap["next_class"]["course"] == "ECE999"
    assert snap["next_class"]["open_tasks"][0]["title"] == "Lab 1 prelab"

    from app.device import app as device
    with TestClient(device) as d:
        assert d.get("/device/screen", headers=H).status_code == 401
        assert d.get("/now", headers=DH).status_code == 404
        pages = d.get("/device/screen", headers=DH).json()["pages"]
        assert all(len(line) <= 21 for p in pages for line in p["lines"])


def test_expired_term_is_ignored(client):
    client.post("/courses", headers=H, json={"code": "OLD100"})
    client.post("/schedule", headers=H, json={"course_code": "OLD100", "weekday": "mon", "start_time": "09:00",
                                             "end_time": "10:00", "end_date": "2000-01-01"})
    assert client.get("/now", headers=H).json()["next_class"] is None


def test_hop_limit(client, monkeypatch):
    seen = fake_llm(monkeypatch, call("list_tasks"))
    client.post("/ask", headers=H, json={"prompt": "loop", "route": "deep"})
    assert len(seen) == 9 and seen[-1]["tools"] is None and seen[0]["model"] == "openrouter/free"


def test_only_free_model_routes_are_allowed(client, monkeypatch):
    from app.agent import resolve_model
    from app.errors import AppError
    assert resolve_model("fast") == "openrouter/free"
    assert resolve_model("deep") == "openrouter/free"
    with pytest.raises(AppError):
        resolve_model("openai/gpt-4o")


def test_gateway_blocks_paid_model_ids(monkeypatch):
    from app.connectors import openrouter
    from app.errors import AppError
    with pytest.raises(AppError):
        openrouter.chat("openai/gpt-4o", [{"role": "user", "content": "hi"}])
    with pytest.raises(AppError):
        openrouter._require_free_model("openai/whisper-large-v3")


def test_voice(env, monkeypatch):
    from app.connectors import openrouter
    from app.device import app as device
    got = {}
    monkeypatch.setattr(openrouter, "transcribe", lambda wav: got.update(head=wav[:4]) or "add milk to my list")
    fake_llm(monkeypatch, call("add_task", title="milk"), {"role": "assistant", "content": "Added milk."})
    with TestClient(device) as d:
        r = d.post("/device/voice", headers=DH, content=b"\x00\x01" * 16000)
        assert r.status_code == 200, r.text
        assert got["head"] == b"RIFF" and r.json()["answer"] == ["Added milk."]
        assert d.post("/device/voice", headers=DH, content=b"\x00" * 10).status_code == 422
        assert d.post("/device/voice", headers=DH, content=b"\x00" * 500000).status_code == 413


def test_quercus_import(client, monkeypatch):
    from app import services
    from app.config import get_settings
    client.post("/courses", headers=H, json={"code": "ECE334"})
    ics = ("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:event-assignment-7\r\n"
           "DTSTART:29990101T045900Z\r\nSUMMARY:Lab 2 [ECE334H1 S LEC0101]\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n")
    monkeypatch.setenv("QUERCUS_ICS_URL", "https://example.invalid/feed.ics")
    get_settings.cache_clear()
    monkeypatch.setattr(services.httpx, "get", lambda *a, **k: httpx.Response(
        200, content=ics, request=httpx.Request("GET", "https://example.invalid")))
    assert client.post("/tasks/import-quercus", headers=H).json() == {"added": 1, "updated": 0}
    assert client.post("/tasks/import-quercus", headers=H).json() == {"added": 0, "updated": 1}
    assert client.get("/tasks", headers=H).json()[0]["course"] == "ECE334"


def test_cached_calendar_on_another_host(env, tmp_path, monkeypatch):
    """iCloud puts calendars on pNN-caldav.icloud.com, not the host you log in to."""
    from app.config import get_settings
    from app.connectors import apple_cal
    url = "https://p42-caldav.icloud.com:443/123/calendars/home/"
    get_settings().apple_token_file.write_text(json.dumps(
        {"server": get_settings().apple_caldav_url, "calendars": [{"name": "Home", "url": url}]}))
    [(name, cal)] = apple_cal._calendars()
    assert name == "Home" and str(cal.url) == url



def test_csv_profile_timetables_and_class_lookup(client):
    n = client.get("/timetable/n", headers=H)
    m = client.get("/timetable/m", headers=H)
    assert n.status_code == 200 and n.json()["count"] == 23
    assert m.status_code == 200 and m.json()["count"] == 0
    from app import timetable
    block = timetable.class_at("n", "Monday", "09:30")
    assert block["course_code"] == "ECE295H1 S"
    assert block["kind"] == "LEC"
    assert block["location"] == "MC 102"
    assert timetable.class_at("n", "Monday", "12:00") is None
    assert timetable.class_at("m", "Monday", "09:30") is None


def test_assistant_uses_selected_profile_for_class_time(client, monkeypatch):
    fake_llm(monkeypatch, call("lookup_class_at", profile="n", day="Monday", time="09:30"),
             {"role": "assistant", "content": "You have ECE295H1 S lecture in MC 102."})
    result = client.post("/ask", headers=H,
                         json={"prompt": "What class do I have Monday at 9:30?", "profile": "n"}).json()
    assert result["answer"].startswith("You have ECE295H1")
    assert "lookup_class_at" in result["tools_used"]


def test_research_engine_is_profile_isolated_and_analysis_is_cautious(client, monkeypatch):
    from app import research_engine
    from app.connectors import openrouter

    sample = {
        "source_id": "2601.12345", "title": "AI-assisted proof methods in quantum theory",
        "authors": "A. Researcher", "abstract": "We study formal reasoning for quantum information.",
        "url": "https://arxiv.org/abs/2601.12345", "pdf_url": "",
        "published_at": "2026-12-20T00:00:00Z", "categories": ["quant-ph"],
        "topic": "quantum_physics",
    }
    monkeypatch.setattr(research_engine, "_fetch_topic", lambda topic, query, limit:
                        [dict(sample, topic=topic)] if topic == "quantum_physics" else [])
    monkeypatch.setattr(research_engine.brain, "web_search", lambda query, limit: [])
    n = client.post("/brain/n/research/discover", headers=H, params={"limit": 10})
    assert n.status_code == 200 and n.json()["discovered"] == 1
    assert client.get("/brain/m/research", headers=H).json() == []

    monkeypatch.setattr(research_engine, "_fetch_full_text", lambda source_id: None)
    monkeypatch.setattr(openrouter, "chat", lambda *a, **k: {
        "role": "assistant", "content": json.dumps({
            "plain_language_summary": "A cautious summary.",
            "verification_status": "verified",
            "step_by_step_explanation": ["The abstract gives only a high-level method."]
        })})
    result = client.post("/brain/n/research/2601.12345/analyze", headers=H)
    assert result.status_code == 200
    assert result.json()["evidence_level"] == "title_and_abstract_only"
    assert result.json()["analysis"]["verification_status"] == "not_independently_verified"
    assert client.get("/brain/m/research/2601.12345", headers=H).status_code == 404
