from functools import lru_cache
from pathlib import Path
from zoneinfo import ZoneInfo

from pydantic import field_validator
from pydantic_settings import BaseSettings, SettingsConfigDict

ROOT = Path(__file__).resolve().parent.parent


class Settings(BaseSettings):
    model_config = SettingsConfigDict(env_file=ROOT / ".env", extra="ignore")

    timezone: str = "America/Toronto"
    db_path: Path = Path("data/inferno.db")
    openrouter_api_key: str = ""
    llm_base_url: str = "https://openrouter.ai/api/v1"
    llm_model_fast: str = "~google/gemini-flash-latest"
    llm_model_deep: str = "~anthropic/claude-sonnet-latest"
    stt_model: str = "openai/whisper-large-v3"
    apple_calendar_id: str = ""
    apple_credentials_file: Path = Path("secrets/credentials.json")
    apple_token_file: Path = Path("secrets/token.json")
    apple_caldav_url: str = "https://caldav.icloud.com"
    api_bearer_token: str = ""
    device_token: str = ""
    quercus_ics_url: str = ""

    @field_validator("db_path", "apple_credentials_file", "apple_token_file")
    @classmethod
    def absolute(cls, v: Path) -> Path:
        return v if v.is_absolute() else ROOT / v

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
