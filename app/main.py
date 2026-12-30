from pathlib import Path
from typing import Literal

from fastapi import APIRouter, Depends, FastAPI
from fastapi.responses import FileResponse
from pydantic import BaseModel, Field, model_validator

from . import agent, brain, context_engine, db, research_engine, services, timetable
from .common import install_error_handlers, lifespan
from .config import get_settings
from .connectors import apple_cal
from .security import require_api

app = FastAPI(title="inferno", lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
install_error_handlers(app)
api = APIRouter(dependencies=[Depends(require_api)])
HHMM = r"^([01]\d|2[0-3]):[0-5]\d$"
DATE = r"^\d{4}-\d{2}-\d{2}$"


class Course(BaseModel):
    code: str = Field(min_length=2, max_length=20)
    name: str = ""


class Block(BaseModel):
    course_code: str
    weekday: Literal["mon", "tue", "wed", "thu", "fri", "sat", "sun"]
    start_time: str = Field(pattern=HHMM)
    end_time: str = Field(pattern=HHMM)
    location: str = ""
    kind: str = "LEC"
    start_date: str | None = Field(None, pattern=DATE)
    end_date: str | None = Field(None, pattern=DATE)

    @model_validator(mode="after")
    def order(self):
        if self.end_time <= self.start_time:
            raise ValueError("end_time must be after start_time")
        return self


class Location(BaseModel):
    zone: str | None = Field(None, max_length=60)
    lat: float | None = Field(None, ge=-90, le=90)
    lon: float | None = Field(None, ge=-180, le=180)


class Event(BaseModel):
    title: str = Field(min_length=1, max_length=200)
    start_iso: str
    end_iso: str
    description: str = ""


class Task(BaseModel):
    profile: Literal["n", "m"] = "n"
    title: str = Field(min_length=1, max_length=300)
    course_code: str | None = None
    due_iso: str | None = None
    details: str = ""


class Note(BaseModel):
    body: str = Field(min_length=1, max_length=5000)


class Decision(BaseModel):
    approve: bool


class Ask(BaseModel):
    prompt: str = Field(min_length=1, max_length=20000)
    route: Literal["fast", "deep"] = "fast"
    profile: Literal["n", "m"] = "n"


@app.get("/health")
def health():
    s = get_settings()
    db.query("SELECT 1")
    return {"status": "ok", "time": db.now_iso(), "configured": {
        "auth": len(s.api_bearer_token) >= 24, "llm": bool(s.openrouter_api_key),
        "calendar": s.apple_credentials_file.exists(), "quercus": bool(s.quercus_ics_url)}}


@app.get("/")
def index():
    return FileResponse(Path(__file__).parent / "static" / "index.html")


@api.get("/now")
def now(profile: Literal["n", "m"] = "n"):
    return context_engine.build_now_snapshot(profile)


@api.get("/timetable/{profile}")
def profile_timetable(profile: Literal["n", "m"]):
    rows = timetable.load(profile)
    return {"profile": profile.upper(), "count": len(rows), "blocks": rows}


@api.post("/courses", status_code=201)
def add_course(body: Course):
    return services.add_course(body.code, body.name)


@api.get("/courses")
def courses():
    return db.query("SELECT * FROM courses ORDER BY code")


@api.get("/courses/{code}")
def course(code: str):
    return services.course_summary(code)


@api.post("/courses/{code}/notes", status_code=201)
def note(code: str, body: Note):
    return services.add_note(code, body.body)


@api.post("/schedule", status_code=201)
def add_block(b: Block):
    cid = services.course_id(b.course_code)
    day = services.WEEKDAYS.index(b.weekday)
    # "IS" also matches NULL, so re-posting a block updates it instead of duplicating it
    db.execute("DELETE FROM schedule_blocks WHERE course_id=? AND weekday=? AND start_time=? AND kind=? "
               "AND start_date IS ?", (cid, day, b.start_time, b.kind, b.start_date))
    bid = db.execute(
        "INSERT INTO schedule_blocks(course_id,weekday,start_time,end_time,location,kind,start_date,end_date) "
        "VALUES(?,?,?,?,?,?,?,?)",
        (cid, day, b.start_time, b.end_time, b.location, b.kind, b.start_date, b.end_date))
    return {"id": bid, **b.model_dump()}


@api.delete("/schedule/{block_id}")
def delete_block(block_id: int):
    db.execute("DELETE FROM schedule_blocks WHERE id=?", (block_id,))
    return {"ok": True}


@api.get("/schedule")
def schedule():
    return db.query("SELECT b.*,c.code FROM schedule_blocks b JOIN courses c ON c.id=b.course_id "
                    "ORDER BY weekday,start_time")


@api.get("/tasks")
def tasks(profile: Literal["n", "m"] = "n", course: str | None = None, include_done: bool = False):
    return services.list_tasks(course, include_done, profile)


@api.post("/tasks", status_code=201)
def add_task(t: Task):
    return services.add_task(t.title, t.course_code, t.due_iso, t.details, profile=t.profile)


@api.post("/tasks/{task_id}/done")
def done(task_id: int, profile: Literal["n", "m"] = "n"):
    return services.complete_task(task_id, profile=profile)


@api.post("/tasks/import-quercus")
def import_quercus():
    return services.import_quercus()


@api.post("/ingest/location")
def location(loc: Location):
    db.execute("INSERT INTO location_state(id,zone,lat,lon,updated_at) VALUES(1,?,?,?,?) "
               "ON CONFLICT(id) DO UPDATE SET zone=excluded.zone,lat=excluded.lat,lon=excluded.lon,"
               "updated_at=excluded.updated_at", (loc.zone, loc.lat, loc.lon, db.now_iso()))
    return {"ok": True}


@api.get("/calendar/events")
def events(hours_ahead: int = 24):
    return {"events": apple_cal.list_upcoming_events(hours_ahead)}


@api.post("/calendar/add", status_code=201)
def calendar_add(e: Event):
    return services.add_calendar_event(e.title, e.start_iso, e.end_iso, e.description)


@api.get("/approvals")
def approvals(status: str = "pending"):
    return services.list_approvals(status)


@api.post("/approvals/{approval_id}/decide")
def decide(approval_id: int, d: Decision):
    return services.decide(approval_id, d.approve)


@api.post("/approvals/{approval_id}/undo")
def undo(approval_id: int):
    return services.undo(approval_id)


@api.get("/history")
def history(limit: int = 20):
    return db.query("SELECT * FROM ai_history ORDER BY id DESC LIMIT ?", (max(1, min(limit, 100)),))


@api.post("/ask")
def ask(a: Ask):
    return agent.ask(a.prompt, a.route, profile=a.profile)




class BrainItem(BaseModel):
    kind: Literal["memory", "project", "interest", "goal"]
    title: str = Field(min_length=1, max_length=240)
    body: str = Field(default="", max_length=10000)


class PaperSave(BaseModel):
    source_id: str
    title: str
    url: str
    authors: str = ""
    summary: str = ""
    published_at: str = ""
    category: str = ""


class PaperStatus(BaseModel):
    status: Literal["reading", "read", "to_read", "archived"]


@api.get("/brain/{profile}/items")
def brain_items(profile: Literal["n", "m"], kind: str | None = None):
    return brain.list_items(profile, kind)


@api.post("/brain/{profile}/items", status_code=201)
def brain_add_item(profile: Literal["n", "m"], item: BrainItem):
    return brain.add_item(profile, item.kind, item.title, item.body)


@api.patch("/brain/{profile}/items/{item_id}")
def brain_update_item(profile: Literal["n", "m"], item_id: int, status: str):
    return brain.update_item(profile, item_id, status)


@api.get("/brain/{profile}/papers/discover")
def brain_discover(profile: Literal["n", "m"], limit: int = 5):
    return {"papers": brain.discover_papers(profile, limit)}


@api.get("/brain/{profile}/papers")
def brain_papers(profile: Literal["n", "m"], status: str | None = None):
    return brain.list_papers(profile, status)


@api.post("/brain/{profile}/papers", status_code=201)
def brain_save_paper(profile: Literal["n", "m"], paper: PaperSave):
    return brain.save_paper(profile, paper.model_dump())


@api.patch("/brain/{profile}/papers/{paper_id}")
def brain_update_paper(profile: Literal["n", "m"], paper_id: int, update: PaperStatus):
    return brain.set_paper_status(profile, paper_id, update.status)


@api.get("/brain/{profile}/search")
def brain_search(profile: Literal["n", "m"], q: str):
    if len(q.strip()) < 2:
        return {"results": []}
    return {"query": q, "results": brain.web_search(q)}


@api.get("/brain/{profile}/research")
def brain_research_reports(profile: Literal["n", "m"], limit: int = 30):
    return research_engine.list_reports(profile, limit)


@api.post("/brain/{profile}/research/discover")
def brain_research_discover(profile: Literal["n", "m"], limit: int = 20):
    return research_engine.discover(profile, limit)


@api.post("/brain/{profile}/research/{source_id}/analyze")
def brain_research_analyze(profile: Literal["n", "m"], source_id: str):
    return research_engine.analyze(profile, source_id)


@api.get("/brain/{profile}/research/{source_id}")
def brain_research_report(profile: Literal["n", "m"], source_id: str):
    report = research_engine.get_report(profile, source_id)
    if report is None:
        from fastapi import HTTPException
        raise HTTPException(status_code=404, detail="Research item not found")
    return report


@api.get("/brain/{profile}/market")
def brain_market(profile: Literal["n", "m"]):
    return brain.market_snapshot()


@api.get("/brain/{profile}/brief")
def brain_brief(profile: Literal["n", "m"], refresh: bool = False):
    return brain.daily_brief(profile, refresh)


app.include_router(api)
