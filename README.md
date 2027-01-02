# AnimeHub Desktop

Native Windows and Linux application for tracking anime: a personal library, the AnimeHub catalog, managed downloads, and external playback that remembers the exact minute you stopped. It shares the public AnimeHub API with the web app, but does not replicate it: your library and progress live strictly on your machine.

## What It Does

- **Library**, inspired by Steam: left sidebar (search, filter by status or on-disk availability, group by franchise, expand or collapse all) and a task-driven Home pane — *Para ver* (next episode already on disk), *Para descargar* (missing episodes from anime you follow, in one click), and *Hoy* with direct access to the schedule. Switch to the full cover grid or compact list in one click; each anime or franchise page shows your progress, synopsis and metadata, related titles, and episodes paginated in groups of 50.
- **Catalog**: recent episodes, recently added anime, and full catalog browsing with search, format, status, genre, year, and sorting.
- **Schedule**: full Monday-to-Sunday airing grid, *Por día* or *Toda la semana* view, *Solo los que sigo* filter, and web-synced statuses (*Emitido*, *Final*, *Próximo*, *Retrasado*).
- **Native downloads** from MEGA, transfer.it, and Pixeldrain: entire series, remaining episodes, unwatched episodes, ranges, or individual picks. The Downloads view groups tasks by series like Steam, with configurable parallel downloads, live speed graph and rate limit for the native engine, thumbnail or compact table view, and reorderable queue. New items either start in order or wait in *Más tarde* until started manually or during your configured schedule window (*Ajustes → Descargas → Al añadir descargas*). Persistent queue, pause/resume across restarts, automatic retries, and automatic cooldown handling when MEGA quota runs out. MEGA and transfer.it files are decrypted and MAC-verified before appearing in your folder.
- **Playback** in mpv (bundled on Windows; system package on Linux) or your preferred external player: PotPlayer, VLC, MPC-HC, and MPC-BE on Windows; VLC, Celluloid, Haruna, SMPlayer, Clapper, and Showtime on Linux (including Flatpak builds), with manual executable selection when a supported player is not auto-detected. AnimeHub queues upcoming downloaded episodes, tracks your playback position, and marks episodes watched on completion without altering your player's settings. Any other default app marks the episode watched when opened. You can also mark any episode manually as watched, unwatched, or in progress at a specific minute. The **playlist** lets you order episodes across different anime and play them back-to-back, removing each as it finishes. [How it tracks each player](#players).
- **New episodes**: checks your library while open (including in the system tray), notifies you, and — when opted in per anime — downloads new episodes automatically.
- **JDownloader** (optional): downloads hosts available only on MP4Upload or 1Fichier — or everything if chosen as your primary engine — straight into AnimeHub's folder with live progress in Downloads. Connects via local API or remotely via MyJDownloader, storing only derived keys in your OS credential store (Windows Credential Manager or Linux Secret Service). Cancelling tasks while JDownloader is offline removes them immediately from the queue and syncs the cancellation silently once JDownloader reconnects.
- **Linked devices & in-app updates**: pair browsers from AnimeHub Web to send downloads straight to your desktop, and receive Ed25519-verified delta updates (`.ahpack` on Windows, `.zsync` on Linux AppImage) with automatic pre-update library backup and rollback.

## Building

Requirements: Visual Studio 2022 (or Build Tools) with *Desktop development with C++*, Qt 6.12 LTS for MSVC 2022 64-bit with **Qt Image Formats** (covers are WebP), and CMake 4.0 or later.

```powershell
.\scripts\build.ps1                         # Debug build and tests
.\scripts\build.ps1 -Configuration Release  # Ready-to-run Release folder
```

The script configures MSVC, Qt, and CMake only for its own process and leaves global `PATH` untouched. Pass `-Fresh` to reconfigure from scratch. Set `QT_ROOT` if Qt is installed in a non-default path.

The first configure downloads **aria2 1.37.0** and **mpv 0.42.0** (official MSVC build) from their official releases and verifies their SHA-256 hashes (pinned in [`cmake/Engines.cmake`](cmake/Engines.cmake)); they are cached in `out/engine-cache` for subsequent builds.

On Linux (Ubuntu 24.04 or equivalent): GCC 14, CMake 4.0+, Qt 6.12 LTS `linux_gcc_64` with **Qt Image Formats**, `libssl-dev`, `libsecret-1-dev`, plus `mpv` and `aria2` for runtime and tests. With `QT_ROOT` pointing to the kit:

```bash
cmake --preset linux-debug && cmake --build --preset linux-debug && ctest --preset linux-debug
cmake --preset linux-release && cmake --build --preset linux-release && ./scripts/package-linux.sh
```

The first configure downloads the icon font (Uno Fluent Icons) and verifies its SHA-256 hash. From Windows, [`scripts/linux-build.Dockerfile`](scripts/linux-build.Dockerfile) provides the same environment in a container.

## Installation

Each release is published under [Releases](https://github.com/duardor968/animehub-desktop/releases) alongside `SHA256SUMS.txt` to verify every artifact.

**Windows** 10 (1903) or later — no separate Qt or Visual C++ installation required:

- `AnimeHub-<version>-setup.exe`: per-user installer (no admin rights required) installing into `%LOCALAPPDATA%\Programs\AnimeHub`. Adds a Start Menu shortcut and uninstalls via Settings → Apps; uninstalling asks before deleting your library and never touches downloaded videos.
- `AnimeHub-<version>-win64.zip`: portable folder runnable from anywhere without installing.

For USB / portable use, create an empty file named `portable` next to `AnimeHub.exe` (or next to the AppImage): library, settings, caches, and default downloads stay inside `data` in that same directory and continue working if the drive letter or folder changes. Account credentials remain in each machine's OS credential store, and neither notifications nor autostart interfere with an installed copy. Downloaded video files remain regular files on disk: if two libraries point at the same video folder, trashing a file from one removes it for both, and enabling auto-download in both downloads independently.

Because binaries are unsigned, Windows SmartScreen warns on first launch.

**Linux** x86-64:

- `animehub_<version>_amd64.deb`, for Ubuntu 24.04+ and derivatives: `sudo apt install ./animehub_<version>_amd64.deb` also installs `mpv` and `aria2`.
- `AnimeHub-<version>-x86_64.AppImage`, for any distribution with glibc 2.39+: `chmod +x` and run. Uses system `mpv` and `aria2`; if either is missing, AnimeHub tells you which package to install.

Application data (library, settings, caches) lives in `%LOCALAPPDATA%\AnimeHub` on Windows and `~/.local/share/AnimeHub` on Linux; downloads default to `Downloads/AnimeHub`. Enabling *Ajustes → General → Abrir en la bandeja al iniciar Windows* (*sesión* on Linux) launches AnimeHub at login, minimized to the tray when available.

AnimeHub creates at most one daily library backup whenever data changes, stored under `backups` inside the data folder (keeping the last 7 daily backups plus 4 weekly backups). Each backup (`.ahbackup`) includes your library, watch progress, settings, and video file paths — never video files, credentials, or the download queue; restoring first backs up your current library. Corrupt libraries are preserved separately in the list for partial recovery. If the library ever fails to open, AnimeHub offers to restore the latest backup, the pre-update snapshot, or whatever remains readable.

When built locally, `out/build/windows-release` is the complete application and `.\scripts\package.ps1` packages it as a release. To test without touching your personal library:

```powershell
.\out\build\windows-release\AnimeHub.exe --data-dir "$env:TEMP\animehub-test"
```

## Players

| Player | How it is tracked | Limits |
| :-- | :-- | :-- |
| mpv | Built-in IPC | On Linux, Anime4K uses the system-assigned GPU even if a faster GPU is present |
| Celluloid | mpv IPC; MPRIS2 if a window is already open | |
| VLC | HTTP interface bound to `127.0.0.1` on a free port with a one-time password | Position is saved in whole seconds. If unreachable: falls back to MPRIS2 on Linux; warns and does not track on Windows. On Linux, another local user can inspect the password while VLC is running |
| PotPlayer | Window title | Reports only the filename: two episodes with the same filename in different folders cannot be disambiguated, and another manually opened file with the same name counts as that episode |
| MPC-HC, MPC-BE | `/slave` IPC API | MPC-BE reports only the filename, like PotPlayer |
| Haruna, SMPlayer, Clapper | MPRIS2 | Seeks to the saved minute after opening (the start may flash briefly). SMPlayer and Clapper reuse an existing window; Haruna is not tracked if another instance was already open |
| Showtime | MPRIS2 | Single episode at a time, no playlist handoff |

In playlist playback, each episode starts at its saved position and watch progress updates its own anime. The first episode opens directly at that position (and all subsequent ones too in mpv and VLC; other players seek upon transition). Returning to a partially watched episode resumes where you left off. Filename-only players cannot distinguish two playlist items sharing a filename in different folders and skip tracking both.

Starting another episode closes the AnimeHub-launched player after saving its position (Clapper refuses close requests: it pauses and opens the next episode in the same window). Closing AnimeHub leaves the video playing and stops tracking it on relaunch.

## Tests

Running `build.ps1` in Debug executes `ctest`: strict API contract parsing, offline cache, SQLite library, MEGA encryption against OpenSSL-generated vectors, MyJDownloader protocol against the web library, full download queue with real aria2 against a local server (pause, cancel, quota, restart recovery, corrupt files), and headless playback with real mpv. Other players are tested against protocol fakes; `real-players-test` runs real installed players when listed in `ANIMEHUB_TEST_PLAYERS` (`vlc=/usr/bin/vlc;haruna=flatpak:org.kde.haruna`) on an offscreen display.

## Structure

- `src/core`: UI-free domain layer (API, SQLite library, downloads, playback, and small OS platform interfaces).
- `src/app`: QML-facing view models, system tray, notifications, and startup.
- `qml`: Qt Quick UI built on the custom `qml/controls` style.
- `tests`: Qt Test suite with real API fixtures and headless smoke walkthroughs.

## Related Repositories

- [AnimeHub API](https://github.com/duardor968/animehub-api): REST/OpenAPI contract and AnimeAV1 processing (the desktop app performs no scraping).
- [AnimeHub Frontend](https://github.com/duardor968/animehub-frontend): public web client.

## License

[GNU GPL v3 or later](LICENSE). aria2 (GPL-2.0-or-later), mpv (GPL-2.0-or-later), and mpv scripts ModernZ (LGPL-2.1), thumbfast (MPL-2.0), and Anime4K (MIT) are downloaded at build time and shipped with their licenses under `engines/` (on Linux, only the three mpv scripts).
