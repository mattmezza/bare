CREATE TABLE bare_webhook_deliveries (
    id TEXT PRIMARY KEY,
    subscription TEXT NOT NULL,
    topic TEXT NOT NULL,
    body TEXT NOT NULL,
    reference TEXT NOT NULL DEFAULT '',
    status TEXT NOT NULL DEFAULT 'pending' CHECK (status IN ('pending', 'delivered', 'failed')),
    attempts INTEGER NOT NULL DEFAULT 0,
    last_status INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL,
    delivered_at INTEGER
) STRICT;

CREATE INDEX bare_webhook_deliveries_subscription ON bare_webhook_deliveries(subscription, status);
CREATE INDEX bare_webhook_deliveries_reference ON bare_webhook_deliveries(reference) WHERE reference <> '';
