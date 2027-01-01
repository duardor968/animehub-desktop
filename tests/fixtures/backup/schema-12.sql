-- What schema 12 adds to a library of schema 11.
CREATE TABLE anilist_match (
    slug          TEXT PRIMARY KEY REFERENCES anime(slug) ON DELETE CASCADE,
    state         TEXT NOT NULL CHECK (state IN ('linked', 'doubtful', 'missing', 'excluded')),
    manual        INTEGER NOT NULL DEFAULT 0,
    candidates    TEXT NOT NULL DEFAULT '[]',
    sent_progress INTEGER,
    sent_score    INTEGER,
    checked_at    INTEGER NOT NULL
) STRICT;
CREATE TABLE anilist_part (
    slug     TEXT NOT NULL REFERENCES anilist_match(slug) ON DELETE CASCADE,
    part     INTEGER NOT NULL,
    media_id INTEGER NOT NULL,
    title    TEXT NOT NULL DEFAULT '',
    format   TEXT NOT NULL DEFAULT '',
    year     INTEGER NOT NULL DEFAULT 0,
    episodes INTEGER NOT NULL DEFAULT 0,
    page     TEXT NOT NULL DEFAULT '',
    PRIMARY KEY (slug, part)
) STRICT;
CREATE TABLE anilist_pending (
    slug      TEXT PRIMARY KEY REFERENCES anime(slug) ON DELETE CASCADE,
    wanted    TEXT NOT NULL,
    queued_at INTEGER NOT NULL,
    refused   INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE TABLE anilist_account (
    id       INTEGER PRIMARY KEY CHECK (id = 1),
    user_id  INTEGER NOT NULL,
    name     TEXT NOT NULL,
    expired  INTEGER NOT NULL DEFAULT 0
) STRICT;
PRAGMA user_version = 12;
