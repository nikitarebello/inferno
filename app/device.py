"""The only surface the ESP32 can reach: read the screen and send voice. No approvals, no raw API."""
import io
import textwrap
import time
import unicodedata
import wave
from collections import deque
from datetime import datetime

from fastapi import Depends, FastAPI, Request
from starlette.concurrency import run_in_threadpool

from . import agent, context_engine, db
from .common import install_error_handlers, lifespan
from .connectors import openrouter
from .errors import AppError
from .security import require_device

app = FastAPI(title="inferno-device", lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
install_error_handlers(app)

COLS = 21
MAX_AUDIO = 16000 * 2 * 12  # 12 s of 16 kHz mono PCM16
VOICE_PER_HOUR = 40
_voice_calls: deque = deque()
_PUNCT = str.maketrans({"\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"', "\u2013": "-", "\u2014": "-"})


def wrap(text: str, max_lines: int = 30) -> list[str]:
    text = unicodedata.normalize("NFKD", text.translate(_PUNCT)).encode("ascii", "ignore").decode()
    lines = []
    for part in text.splitlines():
        lines += textwrap.wrap(part, COLS)
    return lines[:max_lines]


def _hm(iso: str) -> str:
    return f"{datetime.fromisoformat(iso):%H:%M}"


def _due(iso: str | None) -> str:
    return f"{datetime.fromisoformat(iso):%b %d} " if iso else ""


def screen(profile: str = "n") -> dict:
    snap = context_engine.build_now_snapshot(profile)
    pages = []
    cur, nxt = snap["current_class"], snap["next_class"]
    for title, block in (("NOW", cur), ("NEXT CLASS", nxt)):
        if not block:
            continue
        when = f"{_hm(block['start'])}-{_hm(block['end'])}"
        if block["start"][:10] != snap["now"][:10]:
            when = f"{datetime.fromisoformat(block['start']):%a} {when}"
        lines = wrap(f"{block['course']} {block['kind']}\n{when}\n{block['location']}")
        for t in block["open_tasks"][:3]:
            lines += wrap(f"- {t['title']}", 2)
        pages.append({"title": title, "lines": lines})
    todo = []
    for t in snap["tasks"][:8]:
        todo += wrap(f"- {_due(t['due_at'])}{t['title']}", 2)
    pages.append({"title": "TO DO", "lines": todo or ["Nothing open."]})
    cal = snap["calendar"]
    events = []
    for e in cal["events"][:6]:
        events += wrap(f"{'today' if e['all_day'] else _hm(e['start'])} {e['title']}", 2)
    pages.append({"title": "CALENDAR", "lines": events or ["No events in 24h." if cal["ok"] else "Calendar offline."]})
    last = db.query("SELECT answer FROM ai_history WHERE profile=? ORDER BY id DESC LIMIT 1", (profile,))
    if last:
        pages.append({"title": "LAST ANSWER", "lines": wrap(last[0]["answer"])})
    return {"profile": profile.upper(), "time": f"{datetime.fromisoformat(snap['now']):%H:%M}", "approvals": snap["pending_approvals"],
            "pages": pages}


@app.get("/device/health")
def health():
    return {"status": "ok"}


@app.get("/device/screen")
def get_screen(profile: str = Depends(require_device)):
    return screen(profile)


def handle_voice(pcm: bytes, profile: str = "n") -> dict:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(16000)
        w.writeframes(pcm)
    heard = openrouter.transcribe(buf.getvalue())
    if not heard:
        raise AppError(422, "no_speech", "Did not catch that")
    result = agent.ask(heard, "fast", short=True, profile=profile)
    return {"heard": wrap(heard, 4), "answer": wrap(result["answer"])}


@app.post("/device/voice")
async def voice(request: Request, profile: str = Depends(require_device)):
    """Body: raw little-endian PCM16, 16 kHz, mono."""
    pcm = bytearray()
    async for chunk in request.stream():
        pcm += chunk
        if len(pcm) > MAX_AUDIO:
            raise AppError(413, "too_long", "Recording is longer than 12 seconds")
    if len(pcm) < 16000:
        raise AppError(422, "too_short", "Hold the button while you speak")
    now = time.monotonic()
    while _voice_calls and now - _voice_calls[0] > 3600:
        _voice_calls.popleft()
    if len(_voice_calls) >= VOICE_PER_HOUR:
        raise AppError(429, "rate_limited", "Hourly voice limit reached")
    _voice_calls.append(now)
    return await run_in_threadpool(handle_voice, bytes(pcm[: len(pcm) // 2 * 2]), profile)
