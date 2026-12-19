import asyncio
import logging
from contextlib import asynccontextmanager
from typing import Annotated, Any

import psycopg2
from fastapi import FastAPI, Header, HTTPException, Query, Request
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import RedirectResponse

from app.config import get_settings
from app.models import ApplyResult, Recommendation, Stats
from app.store import RecommendationStore
from app.worker import OptimizerWorker

settings = get_settings()
logging.basicConfig(
    level=getattr(logging, settings.log_level.upper(), logging.INFO),
    format="%(asctime)s %(levelname)s %(name)s: %(message)s",
)
logger = logging.getLogger(__name__)


def check_database() -> bool:
    connection = None
    try:
        connection = psycopg2.connect(settings.postgres_dsn)
        with connection.cursor() as cursor:
            cursor.execute("SELECT 1")
            cursor.fetchone()
        return True
    except Exception:
        return False
    finally:
        if connection is not None:
            connection.close()


@asynccontextmanager
async def lifespan(app: FastAPI):
    store = RecommendationStore(settings)
    await store.connect()
    worker = OptimizerWorker(settings, store)
    app.state.store = store
    app.state.worker = worker
    await worker.start()
    logger.info("QueryShield optimizer API is ready")
    try:
        yield
    finally:
        await worker.stop()
        await store.close()


app = FastAPI(
    title="QueryShield Optimizer API",
    version="1.0.0",
    description="Asynchronous PostgreSQL query-plan optimization and recommendations",
    lifespan=lifespan,
    docs_url=None,
    redoc_url=None,
    openapi_url="/api/openapi.json",
)

app.add_middleware(
    CORSMiddleware,
    allow_origins=settings.cors_origin_list,
    allow_credentials=True,
    allow_methods=["GET", "POST", "OPTIONS"],
    allow_headers=["Content-Type", "X-Confirm-Apply"],
)


def get_store(request: Request) -> RecommendationStore:
    return request.app.state.store


@app.get("/health")
async def health(request: Request) -> dict[str, Any]:
    store: RecommendationStore = request.app.state.store
    worker: OptimizerWorker = request.app.state.worker
    try:
        redis_ok = bool(await store.redis.ping())
    except Exception:
        redis_ok = False
    postgres_ok = await asyncio.to_thread(check_database)
    return {
        "status": "ok" if redis_ok and postgres_ok and worker.running else "degraded",
        "redis": "ok" if redis_ok else "unavailable",
        "postgres": "ok" if postgres_ok else "unavailable",
        "worker": "running" if worker.running else "stopped",
        "bedrock_mode": "mock" if settings.mock_bedrock else "aws",
        "bedrock_model_id": settings.bedrock_model_id,
        "processed_queries": worker.processed,
        "last_error": worker.last_error,
    }


@app.get("/api/v1/recommendations", response_model=list[Recommendation])
async def list_recommendations(
    request: Request,
    limit: Annotated[int, Query(ge=1, le=500)] = 100,
    offset: Annotated[int, Query(ge=0)] = 0,
) -> list[Recommendation]:
    return await get_store(request).list_recommendations(limit=limit, offset=offset)


@app.get("/api/v1/recommendations/{fingerprint}", response_model=Recommendation)
async def get_recommendation(fingerprint: str, request: Request) -> Recommendation:
    recommendation = await get_store(request).get_recommendation(fingerprint)
    if recommendation is None:
        raise HTTPException(status_code=404, detail="Recommendation not found")
    return recommendation


@app.post(
    "/api/v1/recommendations/{fingerprint}/apply",
    response_model=ApplyResult,
)
async def apply_recommendation(
    fingerprint: str,
    request: Request,
    x_confirm_apply: Annotated[str | None, Header(alias="X-Confirm-Apply")] = None,
) -> ApplyResult:
    if x_confirm_apply is None or x_confirm_apply.lower() != "true":
        raise HTTPException(
            status_code=403,
            detail="Applying indexes requires the header X-Confirm-Apply: true",
        )

    store = get_store(request)
    try:
        recommendation, statements = await store.apply_recommendation(fingerprint)
    except KeyError as exc:
        raise HTTPException(status_code=404, detail="Recommendation not found") from exc
    except ValueError as exc:
        raise HTTPException(status_code=400, detail=str(exc)) from exc
    except Exception as exc:
        recommendation = await store.get_recommendation(fingerprint)
        if recommendation is not None:
            await store.mark_failed(recommendation, str(exc))
        logger.exception("Failed to apply recommendation %s: %s", fingerprint, exc)
        raise HTTPException(status_code=500, detail=f"Index application failed: {exc}") from exc

    return ApplyResult(
        fingerprint=fingerprint,
        status=recommendation.status,
        applied_indexes=statements,
        applied_at=recommendation.applied_at,
    )


@app.get("/api/v1/stats", response_model=Stats)
async def get_stats(request: Request) -> Stats:
    return await get_store(request).get_stats()


@app.get("/", include_in_schema=False)
async def root() -> RedirectResponse:
    return RedirectResponse(settings.gui_base_url)


@app.get("/docs", include_in_schema=False)
async def legacy_docs_redirect() -> RedirectResponse:
    return RedirectResponse(settings.gui_base_url)