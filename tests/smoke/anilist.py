"""AniList for the smoke walks: its GraphQL endpoint over the synthetic library, in the shapes the
app asks for (tests/support/fake_anilist.cpp is the one of the C++ tests)."""

import json

TOKEN = "head.eyJzdWIiOiI3NyJ9.signature"
RETURN = f"animehub://anilist#access_token={TOKEN}&token_type=Bearer&expires_in=31536000"
FORMATS = {"TV Anime": "TV", "Película": "MOVIE", "Especial": "SPECIAL", "OVA": "OVA", "ONA": "ONA"}

TWICE = ("Aoi Rensa", "Kumo no Shita no Tennis")  # two there with that name and year
NOWHERE = ("Fuyu no Denwa",)
AHEAD = {"Lemon Soda Detectives": 9, "Paper Moon Highway": 6}  # watched further there
LEVEL = ("Garasu no Mori", "Shiroi Kiro", "Yama no Pianist")  # as here already


class AniList:
    def __init__(self, library, art=""):
        self.art = art  # where the posters are served
        self.media, self.entries = {}, {}
        self.saved = []  # (title, progress, status), as they were asked for
        self.refuse = set()  # titles it does not take
        self.down = False  # it answers nothing useful
        self.expired = False
        for work in library.works:
            title = work["title"]
            if not work["library"] or title in NOWHERE:
                continue
            for copy in range(2 if title in TWICE else 1):
                self._add(work, 20000 + int(work["id"]) * 10 + copy, title)
            number = 20000 + int(work["id"]) * 10
            if title in AHEAD:
                self.entries[number] = {"status": "CURRENT", "progress": AHEAD[title], "score": 0}
            elif title in TWICE:
                pass  # on the list it would be known which one it is
            elif title in LEVEL:
                self.entries[number] = {"status": "COMPLETED", "progress": work["total"], "score": 0}
            elif len(work["watched"]) > 3:
                self.entries[number] = {"status": "CURRENT", "progress": 2, "score": 0}

    def _add(self, work, number, title):
        self.media[number] = {
            "id": number,
            "title": {"romaji": title, "english": None, "native": None},
            "synonyms": [],
            "format": FORMATS[work["kind"]],
            "status": {"AIRING": "RELEASING", "UPCOMING": "NOT_YET_RELEASED"}.get(
                work["status"], "FINISHED"
            ),
            "episodes": work["total"],
            "startDate": {"year": work["year"]},
            "siteUrl": f"https://anilist.co/anime/{number}",
            "coverImage": {"medium": work["art"] and f"{self.art}poster/{work['art']}.png"},
        }

    def answer(self, headers, body):
        """The status and the body for a request."""
        asked = json.loads(body)
        query, variables = asked["query"], asked.get("variables") or {}
        if self.down:
            return self._error(503, "Service Unavailable")
        if self.expired or headers.get("Authorization") != f"Bearer {TOKEN}":
            return self._error(400, "Invalid token")
        if "SaveMediaListEntry" in query:
            return self._save(variables)
        if "MediaListCollection" in query:
            entries = [{**entry, "media": self.media[one]} for one, entry in self.entries.items()]
            return self._data("MediaListCollection", hasNextChunk=False, lists=[{"entries": entries}])
        if "Viewer" in query:
            return self._data("Viewer", id=77, name="mika_prueba")
        if "id_in" in query:
            found = [{**self.media[one], "mediaListEntry": self.entries.get(one)}
                     for one in variables["ids"] if one in self.media]  # fmt: skip
            return self._data("Page", media=found)
        text = variables["text"].casefold()
        return self._data("Page", media=[one for one in self.media.values()
                                         if text in one["title"]["romaji"].casefold()][:10])  # fmt: skip

    def _save(self, variables):
        media = self.media.get(variables["media"])
        if not media:
            return self._error(404, "Not Found.")
        title = media["title"]["romaji"]
        if title in self.refuse:
            return self._error(400, "validation")
        entry = self.entries.setdefault(
            variables["media"], {"status": "CURRENT", "progress": 0, "score": 0}
        )
        for ours, theirs in (("progress", "progress"), ("status", "status"), ("scoreRaw", "score")):
            if variables.get(ours) is not None:
                entry[theirs] = variables[ours]
        self.saved.append((title, entry["progress"], entry["status"]))
        return self._data("SaveMediaListEntry", **entry)

    @staticmethod
    def _data(kind, **fields):
        return 200, {"data": {kind: fields}}

    @staticmethod
    def _error(status, message):
        return status, {"data": None, "errors": [{"message": message, "status": status}]}
