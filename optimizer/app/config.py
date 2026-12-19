from functools import lru_cache

from pydantic import Field
from pydantic_settings import BaseSettings, SettingsConfigDict


class Settings(BaseSettings):
    model_config = SettingsConfigDict(
        env_file=".env",
        env_file_encoding="utf-8",
        extra="ignore",
        populate_by_name=True,
    )

    app_name: str = "QueryShield Optimizer"
    log_level: str = "INFO"

    redis_host: str = "redis"
    redis_port: int = 6379
    redis_db: int = 0
    redis_password: str | None = None
    slow_queue: str = "queryshield:slow_queue"

    postgres_host: str = "postgres"
    postgres_port: int = 5432
    postgres_db: str = "queryshield"
    postgres_user: str = "queryshield"
    postgres_password: str = "queryshield"
    statement_timeout_ms: int = 3000
    explain_connect_timeout_seconds: int = 5

    aws_region: str = Field(default="us-east-1", validation_alias="AWS_REGION")
    bedrock_model_id: str = Field(
        default="amazon.ergo-v1:0", validation_alias="BEDROCK_MODEL_ID"
    )
    aws_access_key_id: str | None = Field(default=None, validation_alias="AWS_ACCESS_KEY_ID")
    aws_secret_access_key: str | None = Field(
        default=None, validation_alias="AWS_SECRET_ACCESS_KEY"
    )
    aws_session_token: str | None = Field(default=None, validation_alias="AWS_SESSION_TOKEN")
    mock_bedrock: bool = True

    worker_poll_timeout_seconds: int = 5
    optimization_lock_ttl_seconds: int = 300
    cors_origins: str = "http://localhost:9095,http://localhost:5173"
    gui_base_url: str = "http://localhost:9095"

    @property
    def redis_url(self) -> str:
        auth = ""
        if self.redis_password:
            auth = f":{self.redis_password}@"
        return f"redis://{auth}{self.redis_host}:{self.redis_port}/{self.redis_db}"

    @property
    def cors_origin_list(self) -> list[str]:
        return [origin.strip() for origin in self.cors_origins.split(",") if origin.strip()]

    @property
    def postgres_dsn(self) -> str:
        return (
            f"host={self.postgres_host} port={self.postgres_port} "
            f"dbname={self.postgres_db} user={self.postgres_user} "
            f"password={self.postgres_password} "
            f"connect_timeout={self.explain_connect_timeout_seconds}"
        )


@lru_cache
def get_settings() -> Settings:
    return Settings()