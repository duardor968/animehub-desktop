"""One HTML page with the captures of a run or, given an earlier one, with what changed between
the two: before, after and difference, side by side. Captures are paired by size and name."""

import os
from html import escape
from pathlib import Path

STYLE = """
:root { color-scheme: dark; font: 14px system-ui, sans-serif; }
body { margin: 24px; background: #101114; color: #e6e6e6; }
section { display: grid; grid-template-columns: repeat(var(--columns), minmax(0, 1fr)); gap: 12px;
          content-visibility: auto; contain-intrinsic-size: auto 400px; }
h2 { grid-column: 1 / -1; margin: 24px 0 0; font-size: 15px; }
figure { margin: 0; }
figcaption { color: #9a9ea6; margin-bottom: 4px; }
img { display: block; width: 100%; }
.difference { display: grid; isolation: isolate; filter: brightness(4); }
.difference img { grid-area: 1 / 1; }
.difference img + img { mix-blend-mode: difference; }
"""


def write(after, before, sizes, only, changed):
    """Writes sheet.html among the captures of `after`; returns its path and a summary. Only what
    this run was asked for is compared: `sizes`, and names that begin with one of `only`.
    `changed` are the captures that look different from their namesake of `before`."""

    def captures(folder):
        return {
            f"{size}/{file.stem}": file
            for size in sizes
            for file in (folder / size).glob("*.png")
            if not only or file.name.startswith(tuple(only))
        }

    page = after / "sheet.html"
    new = captures(after)
    old = captures(before) if before else {}

    def image(file):
        try:
            address = Path(os.path.relpath(file, after)).as_posix()
        except ValueError:  # on another drive
            address = file.as_uri()
        return f'<img src="{escape(address)}" loading="lazy" alt="">'

    def figure(caption, *files):
        images = "".join(map(image, files))
        if len(files) == 2:
            images = f'<div class="difference">{images}</div>'
        return f"<figure><figcaption>{caption}</figcaption>{images}</figure>"

    added, gone = sorted(new.keys() - old.keys()), sorted(old.keys() - new.keys())
    sections = [
        (3, name, figure("Before", old[name]) + figure("After", new[name])
         + figure("Difference", old[name], new[name]))
        for name in sorted(changed)
    ]  # fmt: skip
    sections += [(1, f"{name} (only before)", figure("Before", old[name])) for name in gone]
    sections += [
        (1, f"{name} (new)" if before else name, figure("After" if before else "", new[name]))
        for name in added
    ]
    summary = (
        f"{len(changed)} changed, {len(added)} new, {len(gone)} gone, "
        f"{len(new) - len(added) - len(changed)} the same"
        if before
        else f"{len(new)} captures"
    )
    body = "".join(
        f'<section style="--columns: {columns}"><h2>{escape(title)}</h2>{figures}</section>\n'
        for columns, title, figures in sections
    )
    page.write_text(
        f'<!doctype html>\n<html lang="en"><meta charset="utf-8"><title>AnimeHub · {summary}'
        f"</title>\n<style>{STYLE}</style>\n<h1>{summary}</h1>\n{body}</html>\n",
        encoding="utf-8",
    )
    return page, summary
