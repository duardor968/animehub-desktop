-- What schema 11 adds to a library of schema 10.
ALTER TABLE anime ADD COLUMN score INTEGER CHECK (score BETWEEN 1 AND 10);
ALTER TABLE anime ADD COLUMN note TEXT NOT NULL DEFAULT '';
ALTER TABLE anime ADD COLUMN audio TEXT CHECK (audio IN ('SUB', 'DUB'));
ALTER TABLE anime ADD COLUMN watch_later INTEGER NOT NULL DEFAULT 0;
ALTER TABLE anime ADD COLUMN keep_ahead INTEGER NOT NULL DEFAULT 0;
ALTER TABLE anime_relation ADD COLUMN kind TEXT NOT NULL DEFAULT '';
CREATE TABLE viewing (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    slug       TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    number     REAL NOT NULL,
    source     TEXT NOT NULL CHECK (source IN ('player', 'marked', 'imported')),
    started_at INTEGER NOT NULL,
    ended_at   INTEGER NOT NULL,
    watched_ms INTEGER NOT NULL DEFAULT 0,
    finished   INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE INDEX viewing_ended ON viewing(ended_at);
CREATE INDEX viewing_episode ON viewing(slug, number);
INSERT INTO viewing (slug, number, source, started_at, ended_at, watched_ms, finished)
    SELECT slug, number, 'imported', state_at - duration_ms, state_at, duration_ms, 1
    FROM episode WHERE state = 2 AND state_at IS NOT NULL ORDER BY state_at, slug, number;
CREATE TABLE up_next (
    position INTEGER PRIMARY KEY,
    slug     TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    number   REAL NOT NULL,
    added_at INTEGER NOT NULL,
    UNIQUE (slug, number)
) STRICT;
PRAGMA user_version = 11;
