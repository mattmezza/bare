CREATE TABLE site_content (
    slug TEXT PRIMARY KEY,
    message TEXT NOT NULL CHECK (length(CAST(message AS BLOB)) BETWEEN 1 AND 160)
) STRICT;

INSERT INTO site_content(slug, message)
VALUES ('welcome', 'This text came from SQLite.');
