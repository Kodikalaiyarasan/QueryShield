# QueryShield

QueryShield is a containerized, zero-trust SQL reverse proxy and asynchronous query-plan optimizer for PostgreSQL 16. It speaks the native PostgreSQL v3 wire protocol, so `psql`, psycopg2, and `pgbench` connect to QueryShield exactly as they would connect to PostgreSQL. The C++ data plane never calls an LLM.

## Architecture

```text
 psql / psycopg2 / pgbench
            |
            | PostgreSQL v3, localhost:5433
            v
 +---------------------------+       synchronous       +----------------+
 | QueryShield C++17 Proxy   | <---------------------> | Redis 7        |
 | - SSLRequest decline      |  token bucket / cache   | decision cache |
 | - SQL fingerprinting      |                         | slow queue     |
 | - PII / scan guardrails   |                         +-------+--------+
 | - latency measurement     |                                 |
 +------------+--------------+                                 | BRPOP
              | allowed SQL only                               v
              v                                      +-----------------------+
     +------------------+                            | Python Optimizer      |
     | PostgreSQL 16    | <------ safe EXPLAIN ----- | FastAPI + worker      |
     | 100k orders      |                            | boto3 Bedrock Ergo    |
     | 10k users        | <--- CREATE INDEX -------- | deterministic fallback|
     +------------------+       (confirmed apply)    +-----------+-----------+
                                                                |
                                                                v
                                                    +-----------------------+-----------------------+
                                                     | Web Console (React)   | Optimizer REST API    |
                                                     | localhost:9095        | localhost:8000        |
                                                     +-----------------------+-----------------------+
```

Only the optimizer's background worker performs EXPLAIN analysis and optional Amazon Bedrock calls. Slow-query enqueueing happens after the client response path has been measured; the proxy has no Bedrock/AWS dependency.

## Repository layout

```text
QueryShield/
├── docker-compose.yml
├── .env.example
├── db/init.sql
├── proxy/
│   ├── include/          # C++17 interfaces
│   ├── src/              # Wire protocol, guardrails, Redis, server
│   ├── CMakeLists.txt
│   └── Dockerfile
├── optimizer/
│   ├── app/
│   │   ├── main.py       # FastAPI lifespan + endpoints
│   │   ├── worker.py     # BRPOP background worker
│   │   ├── explainer.py  # read-only EXPLAIN + JSON parser
│   │   ├── bedrock_client.py
│   │   ├── store.py      # Redis state + safe index application
│   │   ├── models.py
│   │   └── config.py
│   ├── requirements.txt
│   └── Dockerfile
├── frontend/
│   ├── src/
│   │   ├── components/   # Dashboard, recommendation drawer, apply dialog
│   │   ├── App.tsx
│   │   ├── api.ts
│   │   ├── types.ts
│   │   └── styles.css
│   ├── nginx.conf        # Same-origin API proxy
│   ├── package.json
│   └── Dockerfile
├── benchmarks/run_benchmark.py
└── tests/
```

## Quick start

Requirements: Docker Engine with Compose v2. No local PostgreSQL or Redis installation is needed.

```bash
cp .env.example .env
docker compose up --build -d
docker compose ps
```

All services have healthchecks. `proxy` and `optimizer` wait for healthy PostgreSQL and Redis instances. The `frontend` console waits for a healthy optimizer. The database volume is initialized once; to reseed from scratch use `docker compose down -v` and then start again.

Open the web console at **http://localhost:9095**. It is the primary interface; Swagger UI and ReDoc are disabled.

Service endpoints:

| Service | Host endpoint | Purpose |
|---|---|---|
| PostgreSQL | `localhost:5432` | Direct administration/optimizer EXPLAIN |
| Redis | `localhost:6379` | Decision cache, token buckets, slow queue |
| QueryShield proxy | `localhost:5433` | Client-facing PostgreSQL wire protocol |
| Optimizer API | `localhost:8000` | Recommendations, apply, stats, health |
| Web Console | `localhost:9095` | Custom React operations dashboard |

Default database credentials are `queryshield` / `queryshield`, database `queryshield`. Change them in `.env` for any non-local deployment.

## Connect through the proxy

```bash
psql "host=localhost port=5433 dbname=queryshield user=queryshield password=queryshield"
```

A normal indexed query passes through:

```sql
SELECT id, status, category, amount
FROM orders
WHERE id = 42;
```

PII access is rejected at the proxy with SQLSTATE `42501`:

```sql
SELECT ssn FROM users LIMIT 1;
-- ERROR: QueryShield Guardrail: Blocked PII column access
```

Aggregates that do not expose PII values are allowed:

```sql
SELECT count(ssn) FROM users;
```

An unbounded protected-table scan is rejected with SQLSTATE `54000`:

```sql
SELECT * FROM orders;
-- ERROR: QueryShield Guardrail: Blocked unbounded full-table scan
```

Bounded and scoped queries pass:

```sql
SELECT * FROM orders LIMIT 10;
SELECT * FROM orders WHERE status = 'shipped';
```

Wildcards on PII tables are also blocked because they implicitly include sensitive columns:

```sql
SELECT * FROM users LIMIT 1;
-- ERROR: QueryShield Guardrail: Blocked PII column access
```

Explicit masking function calls (configured by `PII_MASK_FUNCTIONS`) and allow-listed query fingerprints (`PII_ALLOWLIST_FINGERPRINTS`) are supported for controlled exceptions.

Unscoped writes are rejected:

```sql
DELETE FROM orders;
UPDATE orders SET status = 'cancelled';
```

Rate limiting uses an atomic Redis token bucket per client IP. Excess requests receive SQLSTATE `53300` without reaching PostgreSQL.

## Web Console

Open **http://localhost:9095** for the custom operations dashboard. It replaces Swagger UI as the primary interface and provides:

- Live service health, query counters, blocked threats, queue depth, and optimizer status
- Searchable/filterable recommendations with SQL, EXPLAIN plan nodes, cost, and index details
- A confirmed **Apply Indexes** workflow with SQL preview and a mandatory acknowledgement
- Guardrail policy summaries and live enforcement counters
- Automatic refresh every five seconds

The React frontend is served by nginx. Browser requests to `/api/*` and `/health` are proxied to the optimizer on the same origin, so no separate API URL configuration is needed. The optimizer's default `/` and `/docs` routes redirect to the console; the raw JSON API remains available on port 8000 for automation.

## Optimizer API

```bash
curl http://localhost:8000/health
curl http://localhost:8000/api/v1/stats
curl http://localhost:8000/api/v1/recommendations
curl http://localhost:8000/api/v1/recommendations/<fingerprint>
```

Apply only the indexes in a recommendation, with explicit confirmation:

```bash
curl -X POST \
  -H "X-Confirm-Apply: true" \
  http://localhost:8000/api/v1/recommendations/<fingerprint>/apply
```

Apply validates the model output as simple `CREATE INDEX CONCURRENTLY` statements on `public.orders` or `public.users`, using known columns, then executes through a direct autocommit PostgreSQL connection. Arbitrary LLM-generated SQL is not executed.

### Local mode and Amazon Bedrock

`.env.example` defaults to:

```dotenv
MOCK_BEDROCK=true
BEDROCK_MODEL_ID=amazon.ergo-v1:0
```

Mock mode is not canned output: the worker runs a real `EXPLAIN (FORMAT JSON, BUFFERS)` and derives index DDL from actual plan nodes, filters, costs, and sort keys. If AWS is unavailable while `MOCK_BEDROCK=false`, the client also falls back to this deterministic analyzer.

To use Amazon Bedrock, set `MOCK_BEDROCK=false`, `AWS_REGION`, `BEDROCK_MODEL_ID`, and AWS credentials. The full boto3 `bedrock-runtime` client is implemented with timeouts, retries, strict JSON parsing, and Anthropic/Nova-style response handling.

## Benchmark (real before/after latency)

Install the benchmark's only host dependency if needed:

```bash
pip install psycopg2-binary
python benchmarks/run_benchmark.py
```

The script:

1. Runs 200 copies of the selective orders/filter/sort query through port 5433.
2. Prints baseline p50/p95/p99/mean latency.
3. Waits for the asynchronous optimizer recommendation.
4. Applies the generated composite index through the REST API.
5. Re-runs the identical 200 queries.
6. Prints after p50/p95/p99/mean and exact percentage reductions.

Optional environment variables include `BENCHMARK_ITERATIONS`, `BENCHMARK_WAIT_SECONDS`, `PROXY_HOST`, and `OPTIMIZER_URL`.

## Tests

With the compose stack running, install test dependencies and run:

```bash
pip install -r optimizer/requirements.txt
PYTHONPATH=optimizer pytest -q tests
```

- `test_guardrails.py` uses real psycopg2 connections through the proxy for passthrough, PII blocking, safe aggregate access, full-scan blocking, destructive-write blocking, and Redis token-bucket rate limiting.
- `test_optimizer.py` verifies fingerprint normalization through the real proxy/Redis path, EXPLAIN JSON parsing, deterministic composite index synthesis, the boto3 response parsing path, safe index validation, and Redis deduplication/locking.

## Operational notes

- Redis failures fail open for availability: proxy traffic continues, but rate limiting, decision caching, and slow-query collection are degraded.
- Guardrail decisions are cached as `qs:decision:<sha256>` for one hour.
- Slow fingerprints are deduplicated for five minutes with `qs:queued:<fingerprint>`; optimizer results are persisted under `qs:opt:<fingerprint>`.
- The optimizer uses `transaction_read_only` and a 3-second statement timeout for EXPLAIN and never uses `EXPLAIN ANALYZE`.
- The C++ proxy passes through authentication messages, including SCRAM-SHA-256, rather than terminating client credentials.