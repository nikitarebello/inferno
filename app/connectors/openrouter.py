import base64

import httpx

from ..config import get_settings
from ..errors import AppError


def _post(path: str, body: dict) -> dict:
    s = get_settings()
    if not s.openrouter_api_key:
        raise AppError(503, "llm_not_configured", "OPENROUTER_API_KEY is not set in .env")
    try:
        r = httpx.post(s.llm_base_url.rstrip("/") + path, json=body, timeout=90,
                       headers={"Authorization": f"Bearer {s.openrouter_api_key}", "X-Title": "inferno"})
    except httpx.HTTPError as exc:
        raise AppError(502, "llm_unreachable", f"Could not reach the model gateway: {type(exc).__name__}")
    try:
        data = r.json()
    except ValueError:
        data = {}
    if r.status_code >= 400 or "error" in data:
        err = data.get("error")
        msg = err.get("message") if isinstance(err, dict) else r.text[:300]
        raise AppError(502, "llm_error", f"Gateway returned {r.status_code}: {msg}")
    return data


def _require_free_model(model: str) -> None:
    if not model or len(model) > 160:
        raise AppError(400, "invalid_model", "Invalid OpenRouter model identifier.")
    if model != "openrouter/free" and not model.endswith(":free") and not get_settings().allow_paid_models:
        raise AppError(400, "paid_model_blocked", "Paid models are disabled. Set ALLOW_PAID_MODELS=true to explicitly enable them.")


def chat(model: str, messages: list, tools: list | None = None) -> dict:
    _require_free_model(model)
    body = {"model": model, "messages": messages, "max_tokens": 4000}
    if tools:
        body["tools"] = tools
    data = _post("/chat/completions", body)
    try:
        return data["choices"][0]["message"]
    except (KeyError, IndexError):
        raise AppError(502, "llm_error", "Gateway response had no choices")


def transcribe(audio: bytes, fmt: str = "wav") -> str:
    model = get_settings().stt_model
    _require_free_model(model)
    data = _post("/audio/transcriptions", {
        "model": model,
        "input_audio": {"data": base64.b64encode(audio).decode(), "format": fmt}})
    return str(data.get("text", "")).strip()
