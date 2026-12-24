-- The library of AnimeHub 0.7.1, schema 9, as its own migrations leave it, with one work,
-- its episodes, a file and a finished download.
CREATE TABLE anime (
    slug              TEXT PRIMARY KEY,
    title             TEXT NOT NULL,
    alternative_title TEXT NOT NULL DEFAULT '',
    synopsis          TEXT NOT NULL DEFAULT '',
    poster_url        TEXT NOT NULL DEFAULT '',
    backdrop_url      TEXT NOT NULL DEFAULT '',
    category          TEXT NOT NULL DEFAULT '',
    status            TEXT NOT NULL DEFAULT 'UNKNOWN',
    episode_count     INTEGER,
    genres            TEXT NOT NULL DEFAULT '',
    start_year        INTEGER,
    in_library        INTEGER NOT NULL DEFAULT 0,
    added_at          INTEGER,
    favorite          INTEGER NOT NULL DEFAULT 0,
    notify            INTEGER NOT NULL DEFAULT 1,
    auto_download     INTEGER NOT NULL DEFAULT 0,
    last_activity_at  INTEGER,
    refreshed_at      INTEGER,
    episodes_synced_at INTEGER
, archived INTEGER NOT NULL DEFAULT 0) STRICT;
CREATE TABLE episode (
    slug         TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    number       REAL NOT NULL,
    title        TEXT NOT NULL DEFAULT '',
    image_url    TEXT NOT NULL DEFAULT '',
    published_at INTEGER,
    known_at     INTEGER NOT NULL,
    is_new       INTEGER NOT NULL DEFAULT 0,
    state        INTEGER NOT NULL DEFAULT 0,
    position_ms  INTEGER NOT NULL DEFAULT 0,
    duration_ms  INTEGER NOT NULL DEFAULT 0,
    state_at     INTEGER,
    file_path    TEXT,
    file_size    INTEGER, source_episode_id TEXT NOT NULL DEFAULT '',
    PRIMARY KEY (slug, number)
) STRICT;
CREATE TABLE download (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    slug         TEXT NOT NULL,
    number       REAL NOT NULL,
    anime_title  TEXT NOT NULL,
    audio        TEXT NOT NULL DEFAULT 'SUB',
    origin       TEXT NOT NULL DEFAULT 'manual',
    state        TEXT NOT NULL,
    provider     TEXT,
    source_id    TEXT,
    target_path  TEXT NOT NULL,
    bytes_done   INTEGER NOT NULL DEFAULT 0,
    bytes_total  INTEGER NOT NULL DEFAULT 0,
    error_code   TEXT,
    error_detail TEXT,
    attempts     INTEGER NOT NULL DEFAULT 0,
    retry_at     INTEGER,
    queue_order  INTEGER NOT NULL,
    created_at   INTEGER NOT NULL,
    updated_at   INTEGER NOT NULL,
    finished_at  INTEGER
, paused_with_all INTEGER NOT NULL DEFAULT 0, engine TEXT NOT NULL DEFAULT 'native', engine_endpoint TEXT NOT NULL DEFAULT '', engine_device TEXT NOT NULL DEFAULT '', engine_job_id INTEGER NOT NULL DEFAULT 0, engine_link_ids TEXT NOT NULL DEFAULT '[]', engine_submission TEXT NOT NULL DEFAULT '', engine_phase TEXT NOT NULL DEFAULT '', engine_destination TEXT NOT NULL DEFAULT '', remote_request_id TEXT NOT NULL DEFAULT '', forced INTEGER NOT NULL DEFAULT 0) STRICT;
CREATE TABLE franchise (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    title TEXT NOT NULL
) STRICT;
CREATE TABLE franchise_member (
    franchise_id INTEGER NOT NULL REFERENCES franchise(id) ON DELETE CASCADE,
    slug TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    included INTEGER NOT NULL DEFAULT 1,
    manual INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY(franchise_id, slug)
) STRICT;
CREATE TABLE media_file (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    path TEXT NOT NULL,
    path_key TEXT NOT NULL UNIQUE,
    size INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE TABLE episode_file (
    slug TEXT NOT NULL,
    number REAL NOT NULL,
    file_id INTEGER NOT NULL REFERENCES media_file(id) ON DELETE CASCADE,
    PRIMARY KEY(slug, number, file_id),
    FOREIGN KEY(slug, number) REFERENCES episode(slug, number) ON DELETE CASCADE
) STRICT;
CREATE TABLE download_request_receipt (
    remote_request_id TEXT NOT NULL,
    number REAL NOT NULL,
    audio TEXT NOT NULL,
    slug TEXT NOT NULL,
    task_id INTEGER NOT NULL,
    PRIMARY KEY(remote_request_id, number, audio)
) STRICT;
CREATE TABLE anime_relation (
    source_slug TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    target_slug TEXT NOT NULL REFERENCES anime(slug) ON DELETE CASCADE,
    PRIMARY KEY(source_slug, target_slug)
) STRICT;
CREATE TABLE personal_exclusion (
    slug TEXT PRIMARY KEY REFERENCES anime(slug) ON DELETE CASCADE
) STRICT;
CREATE UNIQUE INDEX download_active_episode ON download(slug, number, audio)
    WHERE state NOT IN ('completed', 'cancelled');
CREATE UNIQUE INDEX download_active_target ON download(target_path COLLATE NOCASE)
    WHERE state NOT IN ('completed', 'cancelled');
CREATE INDEX episode_activity ON episode(slug, state, state_at);
CREATE UNIQUE INDEX franchise_one_membership ON franchise_member(slug) WHERE included = 1;
CREATE UNIQUE INDEX download_remote_episode ON download(remote_request_id, number, audio)
    WHERE remote_request_id <> '';
CREATE INDEX episode_file_file_id ON episode_file(file_id);
CREATE TABLE maintenance (
    name    TEXT PRIMARY KEY,
    done_at INTEGER NOT NULL
) STRICT;
INSERT INTO anime (slug, title, start_year, in_library, added_at, favorite) VALUES ('sousou-no-frieren', 'Sousou no Frieren', 2023, 1, 1766000000000, 1);
INSERT INTO episode (slug, number, known_at, state, state_at, file_path, file_size) VALUES ('sousou-no-frieren', 1, 1766000000000, 2, 1766000000000, 'D:/Descargas/AnimeHub/Sousou no Frieren/Sousou no Frieren - 01.mp4', 11);
INSERT INTO episode (slug, number, known_at, state, position_ms, duration_ms) VALUES ('sousou-no-frieren', 2, 1766000000000, 1, 60000, 1440000);
INSERT INTO media_file (id, path, path_key, size) VALUES (1, 'D:/Descargas/AnimeHub/Sousou no Frieren/Sousou no Frieren - 01.mp4', 'd:/descargas/animehub/sousou no frieren/sousou no frieren - 01.mp4', 11);
INSERT INTO episode_file (slug, number, file_id) VALUES ('sousou-no-frieren', 1, 1);
INSERT INTO download (slug, number, anime_title, state, target_path, queue_order, created_at, updated_at) VALUES ('sousou-no-frieren', 1, 'Sousou no Frieren', 'completed', 'D:/Descargas/AnimeHub/Sousou no Frieren/Sousou no Frieren - 01.mp4', 1, 1766000000000, 1766000000000);
INSERT INTO maintenance (name, done_at) VALUES ('work-folders-by-title', 1766000000000);
PRAGMA user_version = 9;
