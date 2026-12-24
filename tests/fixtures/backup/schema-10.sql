-- What schema 10 adds to a library of schema 9.
CREATE INDEX anime_library ON anime(in_library, archived);
CREATE INDEX anime_poster ON anime(poster_url);
CREATE INDEX anime_backdrop ON anime(backdrop_url);
CREATE INDEX anime_relation_target ON anime_relation(target_slug);
CREATE INDEX episode_image ON episode(image_url);
PRAGMA user_version = 10;
