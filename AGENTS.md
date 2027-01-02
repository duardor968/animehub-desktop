# Agent Instructions

## Purpose

AnimeHub Desktop is a native C++26 + Qt Quick application for Windows and Linux: local library, catalog via AnimeHub API, native downloads, external playback, system tray, and notifications. Agent instructions, repository documentation, code, file names, identifiers, and commits are written in English; user-facing app copy and release notes (`docs/novedades/X.Y.Z.md`) remain in Spanish.

## Product Boundaries

- Does not replicate AnimeHub Web. Consumes `animehub-api` under `/api/v1`, with local response caching for offline use.
- No scraping in C++: AnimeAV1 is processed only on the server.
- The library is local, private, and rebuildable (SQLite). Watched and favorite states are data, not folders.
- Native downloads only from MEGA and transfer.it (MEGA public API, AES-CTR decryption, and MAC verification) and Pixeldrain, always via aria2 over JSON-RPC. Other hosts go exclusively through JDownloader (local API or MyJDownloader) as tracked tasks in the same queue: nothing is handed off untracked. Cancelling or removing tasks while JDownloader is offline removes them immediately from the visible queue and silently drains the remote cancellation on reconnect.
- The queue never persists signed URLs, link keys, or credentials; a resumed task re-resolves its source.
- Engines: on Windows, aria2 and mpv are bundled; on Linux, system packages are used (the `.deb` declares them as dependencies; if missing, the app tells the user which package to install).
- External playback: mpv by default, another supported player AnimeHub can track (which ones, how, and with what limits: see the *Players* table in `README.md`, including undetected supported players with manual executable selection), or the system default application (tracked the same if it is one of them; otherwise opening marks the episode watched). No embedded player without a new product decision. Closing AnimeHub does not stop a playing video.
- New-episode notifications are enabled by default; auto-download is opt-in per anime with explicit consent (destination and how to disable it).
- Credentials for optional services live strictly in the OS credential store (Windows Credential Manager, Secret Service via libsecret on Linux); for MyJDownloader, only derived keys are stored. A test profile (`--data-dir`) stores linked-device credentials in its own folder.

## Interface

- Reference: Steam's library. Top tabs (`Biblioteca · Catálogo · Horario · Descargas`) and Settings in a modal dialog; inside `Biblioteca`, left sidebar (`Inicio · Animes · Historial`) and right pane showing Home, cover grid/list, anime/franchise detail page, or the playlist opened from Home. Bottom download bar stays visible while any task remains unfinished (including paused or failed) and briefly after the last task finishes.
- Custom style: the `AnimeHub.Controls` module (`qml/controls`, built on `QtQuick.Templates` with zero private Qt APIs) provides every control, including Qt-opened popups. Pages import `QtQuick`, `AnimeHub`, and `AnimeHub.Controls`, never `QtQuick.Controls`. Colors, metrics, and durations come from `Tokens`, which tracks theme (`Ajustes › Apariencia`), high contrast, and reduced motion: literal colors are allowed only directly over artwork. `Theme` holds icons and cover dimensions.
- Controls share the *"Barra"* family: 44 px height, 12 px radius, identical body over canvas and over artwork. Related controls live in a `Bar` that joins its children (buttons, `SegmentedControl`, combo box, search box, `SpinBox`, `Switch`, padded `Label`): pages declare the pieces, never manual borders or dividers. Active items are underlined; the primary action is the blue piece. Unrelated actions do not share a bar and a lone button is not a bar; in list rows, quiet (`flat`) buttons have no fill until hovered.
- When tight, a bar never wraps: pieces yield in `yields` order, folding into `⋯` (`folded`) or collapsing to icon-only (`keepsIcon`). The primary button's label truncates last and exposes its full text in a tooltip. Piece applicability is controlled by `wanted`, never `visible`. Read the header of `qml/controls/Bar.qml` before authoring a bar; unsupported requests are logged. Any new control paints its surface with `Face` (so it joins cleanly) and implements `wanted` and `folded`.
- Brand accent `#2f81f7`: primary action, selection, focus, and progress only. Icons use Segoe Fluent Icons on Windows and Uno Fluent Icons on Linux with matching code points (`image://glyph/<code>` for `icon.source`; verify any new code point in both fonts; geometric playback icons and the library bookmark are drawn in `GlyphProvider`).
- Reuse `qml/components` before writing new controls: `PosterCard`, `FranchiseStack` (stacked volumes behind the lead cover), `EpisodeCard`, `WideTile`, `Shelf` (horizontal row with arrows); `Backdrop` (artwork dissolving into the canvas); `ActionMenu` with `MenuEntry` (context menu at pointer, no icons); `ModalDialog` with `DialogFoot` (primary action, secondary actions, cancel/close in that order; `apart` isolates a destructive or step-back action on the left); `ConfirmDialog` (with `lasting` when irreversible, focusing close by default) and `Toast`; `ChosenBar` anchored with `RisingBar`; `EmptyState`, `CardBones`, `Notice`, `OfflineNotice`; `PageHeading`, `StateChip`, `ViewSwitch`, `MenuField`. Inspect all components in all three themes via `scripts/smoke.py capture --only pieces` (`tests/qml/Pieces.qml`).
- Pages are created lazily on first open and kept alive (`LazyPage`): external code never assumes a page exists. Pages with `underTabs` start beneath the top tabs so artwork reaches the top edge, and place `TabsScrim` over scrolled content.
- Duardo-approved pieces (preserve; only Duardo changes them): `SelectionMark` (the thumbnail's own corner folding on hover and locking blue with a checkmark when selected, drawn inside `Picture` rather than overlaid), the top-right bookmark in `Catálogo`, the centred play disc in *Para ver* (over vertical anime posters), the always-visible subtle title-copy button in `AnimeHero` and `FranchisePage`, balanced hero posters (`196×278` / `164×233` with `>= 20 px` clearance below the back bar), Horario real weekday tabs with today's blue dot and vertical divider before `Toda la semana`, and Chromium/WinUI 3 `WheelScroll` (1:1 touchpad + smooth discrete wheel).
- Full keyboard navigation, visible focus ring, accessible names, and accessible Press action on every control; the window must work down to its minimum width.
- `FocusPath` (C++) drives Tab traversal across the whole window: it walks list rows in visual order and scrolls focused items into view. Pages do not reimplement it; views declare `property real pinnedTop` / `pinnedBottom` when fixed chrome overlaps their edges, and `property bool settling` while rows animate into place.
- Titles are searched with `TitleSearch` and compared with `foldedTitle` (`src/app/title_search.h`): accent-, case-, and punctuation-insensitive.
- Scroll or select a row in response to model `rowsChanged` or `Qt.callLater`, never inside `rowsInserted`/`rowsRemoved` (the view may not have updated yet).
- Destructive or automatic actions clearly state destination, scope, and recovery (deleted files move to Trash / Recycle Bin).

## Architecture and C++

- `CMAKE_CXX_STANDARD 26`, `CMAKE_CXX_STANDARD_REQUIRED ON`, `CMAKE_CXX_EXTENSIONS OFF`.
- `src/core` has zero UI dependencies; OS-specific functionality (encryption, helper processes, credentials, trash, autostart, notifications) lives behind small interfaces in `src/core/platform` (`*_win.cpp` and `*_linux.cpp`). In `src/app`, minor platform differences ("Show in folder", Settings labels) are handled locally.
- QML is presentation-only; business rules, persistence, and networking stay in C++. QML sees only view models and minimal interfaces (`src/app`), never core domain objects.
- Single-instance library ownership: `takeLibrary` (`src/app/library_turn.h`) acquires the lock before anything reads, restores, or migrates the profile; a second instance hands off to the owner and exits. Any startup work touching the profile runs after the lock. Pre-1.0 instances do not know the lock and are detected via their listener and open-file handle.
- RAII, value types, explicit ownership, `std::expected` for errors. No global singletons.
- New dependencies require a GPL-3.0-or-later-compatible license and a concrete justification. Build-time downloads (Windows engines, Linux icon font, linuxdeploy) are pinned by URL and SHA-256 (`cmake/Pinned.cmake`; linuxdeploy in `scripts/package-linux.sh`).

## Toolchain and Quality

- Windows: MSVC 2022 x64 and Qt 6.12 MSVC with Qt Image Formats; `scripts/build.ps1` configures the toolchain only for its own process (`-Fresh`, `-Configuration Release`, `-SkipTests`).
- Linux: Ubuntu 24.04, GCC 14, Qt 6.12 `linux_gcc_64`, presets `linux-debug` and `linux-release` (binary named `animehub`). From Windows, build inside the `scripts/linux-build.Dockerfile` container; the credential test requires the ephemeral keyring mounted in CI.
- The Release build directory is the install layout: `cmake/Deploy.cmake` deploys Qt and the MSVC runtime and strips unused binaries (verified against loaded modules in a full walkthrough). `scripts/package.ps1` builds the portable zip, Inno Setup per-user installer (`installer/AnimeHub.iss`), and delta update pack (`.ahpack`); `scripts/package-linux.sh` builds the AppImage and `.deb` (Qt under `/opt/animehub`, system dependencies elsewhere). An annotated `vX.Y.Z` tag matching `CMakeLists.txt` publishes all artifacts with a single `SHA256SUMS.txt` via `.github/workflows/release.yml`. Release notes live in `docs/novedades/X.Y.Z.md` (following its `README.md` template): they are displayed inside the app and used as the tag message.
- Format with `.clang-format` (`clang-format`); tests use Qt Test. Download and playback tests run real aria2 and mpv against local test servers with no network access.
- Before delivering cross-cutting changes: format check, `.\scripts\build.ps1` (Debug + `ctest`), and Release launch without Qt on `PATH`.
- Never pop visible windows or dialogs on Duardo's desktop: run tests only through `scripts\build.ps1`, and launch any compiled executable via `scripts\run.ps1 <exe> <args>` (adds Qt `bin` to process `PATH`, runs offscreen, converts missing DLLs/crashes to exit codes). Never invoke `ctest` or `out/*.exe` directly, and never launch real desktop apps (PotPlayer, JDownloader, default player, file manager): resolve them via injectable dependencies substituted in tests.
- Headless captures and interactive flows: `scripts/smoke.py`, using Debug and the synthetic library in `tests/smoke` (no network, no real user data, fixed clock; hidden native window on Windows, Xvfb on Linux).
  - `python scripts/smoke.py capture --out out/before` captures every page, dialog, menu, and state at three sizes. Afterward, `capture --out out/after --before out/before` generates `sheet.html` with before, after, and diff. Filter with `--only catalog downloads-none` and `--sizes 820x700`.
  - `--theme dark|light|contrast` (before the subcommand) selects the appearance (`contrast`: high contrast + reduced motion). Check visual changes across all three.
  - `python scripts/smoke.py flows` exercises every page like a real user and saves a screenshot on failure; runs in both CI pipelines. Use `--repeat 10 --only downloads` to hunt intermittent issues.
  - Scenes and flows locate controls by visible text, accessible name + `role`, or container list (`rows_of`); use `id` only for textless controls.
  - New features ship in the same change with `library.json` data, `scenes.py` coverage, and `flows.py` walkthroughs. `Without a capture` at the end of `capture` flags any uncovered menu or dialog.
  - The smoke driver (`src/app/smoke_driver.h`), fixed clock, and test servers exist only in Debug builds.
  - Single-shot capture of a custom profile: `--data-dir <profile> --smoke-screenshot <png> --smoke-hidden-native`, with `--smoke-page`, `--smoke-settings-page`, `--smoke-anime`, `--smoke-franchise`, `--smoke-library-view`, or `--smoke-archive`.

## Git

- Conventional Commits in English, small focused changes. Branches: `dev` for development, `main` for releases.
- Never commit `out`, binaries, SQLite databases, or personal paths/data.
