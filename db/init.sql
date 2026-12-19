CREATE TABLE users (
    id INTEGER PRIMARY KEY,
    name VARCHAR(120) NOT NULL,
    email VARCHAR(255) NOT NULL,
    ssn CHAR(9) NOT NULL,
    credit_card CHAR(16) NOT NULL,
    region VARCHAR(32) NOT NULL,
    created_at TIMESTAMPTZ NOT NULL
);

CREATE TABLE orders (
    id INTEGER PRIMARY KEY,
    user_id INTEGER NOT NULL,
    status VARCHAR(24) NOT NULL,
    category VARCHAR(32) NOT NULL,
    amount NUMERIC(10, 2) NOT NULL,
    created_at TIMESTAMPTZ NOT NULL
);

INSERT INTO users (id, name, email, ssn, credit_card, region, created_at)
SELECT
    g,
    'User ' || g,
    'user' || g || '@example.test',
    LPAD(g::text, 9, '0'),
    LPAD((4100000000000000::bigint + g)::text, 16, '0'),
    (ARRAY['us-east', 'us-west', 'eu-central', 'eu-west', 'ap-south', 'ap-east'])[1 + (g % 6)],
    TIMESTAMPTZ '2024-01-01 00:00:00+00' + ((g * 313) % 31536000) * INTERVAL '1 second'
FROM generate_series(1, 10000) AS g;

INSERT INTO orders (id, user_id, status, category, amount, created_at)
SELECT
    g,
    1 + ((g * 7919) % 10000),
    (ARRAY['pending', 'processing', 'shipped', 'delivered', 'cancelled'])[1 + (g % 5)],
    (ARRAY['electronics', 'books', 'clothing', 'home', 'sports', 'toys', 'grocery', 'beauty', 'automotive', 'garden'])[1 + (g % 10)],
    ROUND((5 + ((g * 37) % 50000) / 100.0)::numeric, 2),
    TIMESTAMPTZ '2024-01-01 00:00:00+00' + ((g * 3571) % 31536000) * INTERVAL '1 second'
FROM generate_series(1, 100000) AS g;

-- Intentionally no composite indexes on:
--   orders(status, category, created_at)
--   orders(user_id, created_at)
-- so the optimizer has real Seq Scan + Sort plans to improve.
ANALYZE users;
ANALYZE orders;