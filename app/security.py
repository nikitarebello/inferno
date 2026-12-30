import hmac

from fastapi import Depends
from fastapi.security import HTTPAuthorizationCredentials, HTTPBearer

from .config import get_settings
from .errors import AppError

bearer = HTTPBearer(auto_error=False)


def _check(creds: HTTPAuthorizationCredentials | None, expected: str, name: str) -> None:
    if len(expected) < 24:
        raise AppError(503, "auth_not_configured", f"{name} must be set in .env (24+ characters)")
    if creds is None or not hmac.compare_digest(creds.credentials.encode(), expected.encode()):
        raise AppError(401, "unauthorized", "Missing or wrong bearer token")


def require_api(creds=Depends(bearer)) -> None:
    _check(creds, get_settings().api_bearer_token, "API_BEARER_TOKEN")


def require_device(creds=Depends(bearer)) -> str:
    settings = get_settings()
    if creds is None:
        raise AppError(401, "unauthorized", "Missing device bearer token")
    candidates = [
        ("n", settings.device_token_n),
        ("m", settings.device_token_m),
        ("n", settings.device_token),
    ]
    for profile, expected in candidates:
        if len(expected) >= 24 and hmac.compare_digest(creds.credentials.encode(), expected.encode()):
            return profile
    raise AppError(401, "unauthorized", "Unknown device token")
