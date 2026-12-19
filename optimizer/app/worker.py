import asyncio
import logging
from contextlib import suppress

from app.bedrock_client import BedrockOptimizer
from app.config import Settings
from app.explainer import explain_query
from app.models import Recommendation, SlowQuery, utc_now
from app.store import RecommendationStore

logger = logging.getLogger(__name__)


class OptimizerWorker:
    def __init__(self, settings: Settings, store: RecommendationStore):
        self.settings = settings
        self.store = store
        self.bedrock = BedrockOptimizer(settings)
        self.running = False
        self.processed = 0
        self.last_error: str | None = None
        self._task: asyncio.Task[None] | None = None

    async def start(self) -> None:
        if self._task is not None:
            return
        self.running = True
        self._task = asyncio.create_task(self._run(), name="queryshield-optimizer-worker")
        logger.info(
            "Optimizer worker started (mode=%s, queue=%s)",
            "mock" if self.settings.mock_bedrock else "bedrock",
            self.settings.slow_queue,
        )

    async def stop(self) -> None:
        self.running = False
        if self._task is not None:
            self._task.cancel()
            with suppress(asyncio.CancelledError):
                await self._task
            self._task = None
        logger.info("Optimizer worker stopped")

    async def _run(self) -> None:
        while self.running:
            try:
                slow_query = await self.store.next_slow_query()
                if slow_query is None:
                    continue
                await self.process(slow_query)
            except asyncio.CancelledError:
                raise
            except Exception as exc:
                self.last_error = str(exc)
                logger.exception("Unexpected optimizer worker failure: %s", exc)
                await asyncio.sleep(1)

    async def process(self, slow_query: SlowQuery) -> Recommendation | None:
        fingerprint = slow_query.fingerprint

        if await self.store.recommendation_exists(fingerprint):
            await self.store.mark_deduped_llm_call()
            logger.info("Skipping duplicate optimization for %s", fingerprint)
            return await self.store.get_recommendation(fingerprint)

        if not await self.store.acquire_optimization_lock(fingerprint):
            await self.store.mark_deduped_llm_call()
            logger.info("Optimization already in progress for %s", fingerprint)
            return None

        try:
            explain_result = await asyncio.to_thread(
                explain_query, slow_query.sql, self.settings
            )
            summary = explain_result["plan_summary"]
            plan_nodes = explain_result["plan_nodes"]

            advice = await asyncio.to_thread(
                self.bedrock.analyze, slow_query.sql, summary, plan_nodes
            )
            recommendation = Recommendation(
                **advice.model_dump(),
                fingerprint=fingerprint,
                sql=slow_query.sql,
                latency_ms=slow_query.latency_ms,
                total_cost=float(summary.get("total_cost", 0.0) or 0.0),
                plan_rows=int(summary.get("plan_rows", 0) or 0),
                plan_summary=summary,
                plan_nodes=plan_nodes,
                analysis_source=getattr(self.bedrock, "last_analysis_source", "rules"),
                created_at=utc_now(),
            )
            await self.store.save_recommendation(recommendation)
            self.processed += 1
            self.last_error = None
            logger.info(
                "Stored recommendation for %s (%s impact, %d index(es))",
                fingerprint,
                recommendation.estimated_impact,
                len(recommendation.recommended_indexes),
            )
            return recommendation
        except Exception as exc:
            self.last_error = str(exc)
            logger.exception("Optimization failed for %s: %s", fingerprint, exc)
            failed = Recommendation(
                fingerprint=fingerprint,
                sql=slow_query.sql,
                latency_ms=slow_query.latency_ms,
                root_cause="QueryShield could not analyze this query.",
                recommended_indexes=[],
                rewritten_sql=slow_query.sql,
                reasoning="The optimizer worker encountered an execution error; inspect the error field.",
                estimated_impact="LOW",
                status="failed",
                error=str(exc)[:2000],
                analysis_source="error",
                created_at=utc_now(),
            )
            await self.store.save_recommendation(failed)
            return failed
        finally:
            await self.store.release_optimization_lock(fingerprint)