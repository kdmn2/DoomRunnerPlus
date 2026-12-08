# DoomRunnerPlus

DoomRunnerPlus is a fork of [Doom Runner](https://github.com/Youda008/DoomRunner) — a graphical launcher for common Doom source ports (GZDoom, Zandronum, Crispy Doom, PrBoom, Woof, DSDA-Doom, Nugget-Doom, ...), written in C++ with the Qt framework and built around one-click presets for multi-file mods.

This fork was made so the launcher works nicely on a **Steam Deck** and so you can **search for and download WADs** without leaving the app.

## ⚠️ Important: how this was made

This project was produced **entirely with the help of AI** (an AI coding agent). The author has **no coding skills** and only wanted to make a few targeted changes so the original launcher works on the Steam Deck and so WADs can be downloaded from within the app.

Because of this, there is no guarantee of code quality, correctness, or that everything is bug-free. **Use it at your own risk.** The original Doom Runner, on which this is based, is a solid and well-made project — all the credit for that goes to its author.

**Testing:** Only the **Steam Deck AppImage** build has actually been tested. The other packages (Linux zip, Flatpak, Windows, macOS) are built automatically by the CI but have not been tested — they may have issues.

## What's new vs. original Doom Runner

* **WAD Downloader** — browse and download WADs from the [/idgames archive](https://www.doomworld.com/idgames/), the [Cacowards](https://www.doomworld.com/cacowards/) and [Top WADs](https://www.doomworld.com/topwads/) lists, with built-in search, a shared activity log and sortable result columns.

  ![](Screenshots/WadDownloader.png "WAD Downloader")
* **Steam Deck / gamescope support** — fixes the "nested gamescope" crash when running in Steam game mode, adds a configurable gamescope-arguments field, and makes the UI stay legible on the Deck's screen.
* **Touch-friendly UI** — a larger Launch button and a word-wrapped, multi-line "final launch command" display.
* **Adjustable font size** — the whole UI (including the main window) can be scaled up or down from the Initial Setup window.
* **Controller navigation** — a gamepad can drive the launcher directly (D-pad/stick to move, A/B to activate/back, shoulder buttons to switch tabs) via SDL2.
* **Gamepad support for source ports** — a per-preset toggle that passes the correct flag per engine family: `+joy_enable 1` for ZDoom-family ports (GZDoom, UZDoom, ...), `-assign use_game_controller=1` for dsda-doom (and `-nojoy` when off); Woof / Nugget-Doom have controller support on by default.
* **Engine fixes** — launch engines by their full path (instead of a `./name` relative path), load PWADs with the correct `-file` flag (not `-merge`), load BEX patches via `-deh`, and correctly classify Woof as an MBF-family port.
* **Launch reliability** — a guard against accidentally launching two copies of the same engine, plus a diagnostic that shows the engine's console output if it exits within the first ~5 seconds (e.g. when a WAD fails to load).
* **Automated release packages** — Linux AppImage + plain zip + Flatpak, Windows zip, and macOS DMGs (arm64 + x86_64), all built by GitHub Actions and published to the Releases page.

## Using the WAD Downloader

The **WAD Downloader** tab (the rightmost tab in the main window) lets you browse and download WADs without leaving the launcher. It contains three sub-tabs, and downloads land in the folder you choose with **Browse...**. Use the **Autosort**, **Unpack**, **Delete after extracting** and **Download 4 at a time** options to control how the files are saved. Progress and messages appear in the shared activity log at the bottom.

### IdGames
Browse and download from the Doomworld [/idgames archive](https://www.doomworld.com/idgames/).

1. Type a search phrase (at least 3 characters; `*` works as a wildcard) and press **Search**, or press **Show All** to list the whole archive.
2. Tick the entries you want, then press **Download**. The files are saved to the target folder (they are not added to any preset).

### Cacowards
Browse and download WADs from the [Cacowards](https://www.doomworld.com/cacowards/) award list. The list is normally fetched from /idgames on its own. If the automatic refresh is blocked, you can load it manually from your browser:

**Importing the Cacowards via XML:**
1. Press **Generate list**. If the automatic fetch is blocked, the launcher opens [doomwiki's Special:Export page](https://doomwiki.org/wiki/Special:Export) in your browser with all the Cacowards pages pre-listed.
2. In the browser, press **Export** to download the XML file.
3. Back in the launcher, press **Import...** and open that XML file. The Cacowards list is then populated (the entries carry their download paths), and you can download them as usual.

### Top Lists
Browse the [Doomworld Top WADs](https://www.doomworld.com/topwads/) list. Press **Generate list** to populate or refresh it, tick the entries you want, then **Download**.

> **Note:** Downloads are **never** added to a preset automatically — they are only saved to the target folder (and optionally unpacked). To use a downloaded WAD, add it to a preset from the Files tab afterwards.

## Local library, verified downloads and play history

The downloader is complemented by a local library, verified Cacowards downloads and optional play history. These are opt-in: **nothing is migrated automatically**, and the launcher never imports, relinks or adds a file to a preset unless you ask it to.

* **Local library** ([Docs/LocalLibrary.md](Docs/LocalLibrary.md)) — a separate store of files you explicitly **Import files...**. **Edit...** changes personal metadata, **Relink...** re-points a missing record while keeping its identity, and **Add to preset** appends a present, engine-loadable file to the selected preset. Generic `.zip`/`.7z`/`.pk7` archives are not added. The library never scans directories or alters presets on its own, and a broken or read-only store stays read-only.
* **Verified Cacowards downloads** ([Docs/CacowardsCatalog.md](Docs/CacowardsCatalog.md)) — entries backed by the bundled catalog carry a pinned /idgames path, exact size and SHA-256; a download is published only after those checks pass, and a mismatch is rejected. Older/legacy entries (a saved refresh list, an imported XML) are kept but are **not** catalog-verified and are reported as such. The bundled catalog only supplements the list; it does not rewrite or migrate existing entries.
* **Play history** ([Docs/GameSessions.md](Docs/GameSessions.md)) — time is credited only when a launch has exactly one unambiguous, catalogued content target. Multiple distinct mods/content files, opaque custom arguments and uncatalogued targets are skipped; sessions shorter than 5 seconds and failed starts are not counted. A credit is stored once per session, so a retry cannot double-count.
* **Optional previews** — the library can scan bounded README/archive text metadata and extract embedded PNG `TITLEPIC` artwork, and a selected `.zds` save can show its optional `info.json` metadata and `savepic.png` thumbnail. Previews are best-effort: a missing or unsupported file only changes the preview, never the launch or the stored file.

> **Scope:** this is a summary of the current behaviour, not a promise of coverage for every platform or file format; the linked documents describe the exact limits (and only the Steam Deck AppImage build has been tested).

## Download

Pre-built packages are on the [Releases page](https://github.com/kdmn2/DoomRunnerPlus/releases):

* **Linux:**
  * `DoomRunner-<version>-Linux-x86_64.AppImage` — portable bundle, works on the Steam Deck.
  * `DoomRunner-<version>-Linux-x86_64-dynamic_exe.zip` — plain binary.
  * `DoomRunner-<version>-Linux-x86_64-app.flatpak` — Flatpak bundle (and a `-symbols` debug variant).
* **Windows:** `DoomRunner-<version>-Windows-x86_64-static_exe.zip`
* **macOS:** `DoomRunner-<version>-MacOS-<arch>.dmg` for both `arm64` and `x86_64`

## License

This project is licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE). As a fork, it builds on the work of the original Doom Runner, which is also GPLv3.

**Qt acknowledgment.** This application is written with the help of the [Qt framework](https://www.qt.io/). Qt's license requires that its use be publicly acknowledged and its source code be made accessible, which can be found here: https://github.com/qt/qtbase. The exact Qt version is not fixed and can vary based on your operating system or distribution; it should work with anything from Qt 5.15 up to the latest 6.x.

## Credit / original project

The original Doom Runner and its documentation are at https://github.com/Youda008/DoomRunner. The bulk of the launcher's functionality, ideas and original code belong to its author, **Youda008** — this fork only adds the changes listed above, assembled with AI assistance as described above.
