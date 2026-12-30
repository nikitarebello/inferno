from functools import lru_cache
from pathlib import Path
from zoneinfo import ZoneInfo

from pydantic import field_validator
from pydantic_settings import BaseSettings, SettingsConfigDict

ROOT = Path(__file__).resolve().parent.parent


class Settings(BaseSettings):
    model_config = SettingsConfigDict(env_file=ROOT / ".env", extra="ignore", validate_default=True)

    timezone: str = "America/Toronto"
    db_path: Path = Path("data/inferno.db")
    openrouter_api_key: str = ""
    tavily_api_key: str = ""
    allow_paid_models: bool = False
    max_agent_hops: int = 8
    llm_base_url: str = "https://openrouter.ai/api/v1"
    llm_model_fast: str = "openrouter/free"
    llm_model_deep: str = "openrouter/free"
    stt_model: str = "fish-audio/transcribe-2-pro:free"
    apple_calendar_id: str = ""
    apple_credentials_file: Path = Path("secrets/credentials.json")
    apple_token_file: Path = Path("secrets/token.json")
    apple_caldav_url: str = "https://caldav.icloud.com"
    api_bearer_token: str = ""
    device_token: str = ""
    device_token_n: str = ""
    device_token_m: str = ""
    quercus_ics_url: str = ""

    @field_validator("db_path", "apple_credentials_file", "apple_token_file")
    @classmethod
    def absolute(cls, v: Path) -> Path:
        return v if v.is_absolute() else ROOT / v

    @field_validator("llm_base_url")
    @classmethod
    def openrouter_only(cls, v: str) -> str:
        if v.rstrip("/") != "https://openrouter.ai/api/v1":
            raise ValueError("Inferno sends model requests only to https://openrouter.ai/api/v1")
        return "https://openrouter.ai/api/v1"

    @field_validator("llm_model_fast", "llm_model_deep", "stt_model")
    @classmethod
    def valid_model_id(cls, v: str) -> str:
        model = v.strip()
        if not model or len(model) > 160:
            raise ValueError("Model ID must be a non-empty OpenRouter model identifier")
        return model

    @field_validator("max_agent_hops")
    @classmethod
    def valid_hops(cls, v: int) -> int:
        if not 1 <= v <= 12:
            raise ValueError("MAX_AGENT_HOPS must be between 1 and 12")
        return v

    @field_validator("timezone")
    @classmethod
    def valid_zone(cls, v: str) -> str:
        ZoneInfo(v)
        return v

    @property
    def tz(self) -> ZoneInfo:
        return ZoneInfo(self.timezone)


@lru_cache
def get_settings() -> Settings:
    s = Settings()
    s.db_path.parent.mkdir(parents=True, exist_ok=True)
    return s
