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


def require_device(creds=Depends(bearer)) -> None:
    _check(creds, get_settings().device_token, "DEVICE_TOKEN")
