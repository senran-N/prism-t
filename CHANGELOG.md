# Changelog

All notable changes to Prism-T are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.2.0] - 2026-12-21

### Added

- A cover-based bookshelf and a reader for local files, CBZ/ZIP archives and online chapters. Reading position, direction, zoom and layout are saved locally. Open the current page in Studio to edit its translation.
- Multi-source search, catalog browsing and JavaScript source plugins with declared HTTPS origins. The default library has no preconfigured online sources.
- Live bubble previews, editable line breaks, imported TTF/OTF fonts, alignment, spacing, and reusable styles. Studio shows the fitted font size and lets you compare a draft with the saved page.
- Independent fill and stroke colors with an HSV picker, HEX and RGBA inputs, an original-page eyedropper and session swatches.
- Model discovery in Settings, single-box recognition and sequential translation of missing bubbles with a save after each box.
- Authenticated `POST /api/v1/pages/{id}/preview` for read-only typesetting. The response contains the composite PNG and, when available, fitted font sizes.

### Changed

- The native desktop client now uses Etch and Inlay 0.3.1. Service discovery runs alongside graphics initialization, and runtime checks run in the background.
- Reading, previewing and saving use separate requests. Obsolete preview results are discarded when the page or draft changes.

### Fixed

- Single-box recognition no longer advances the saved page revision before the edit is committed. Failed saves retain session drafts, and editing a partially translated page preserves unread bubbles.
- Manual ink and outline choices survive rendering. Fill and stroke alpha are applied independently, including on double outlines.
- Webtoon seam detection reports operator failures. Page and archive handling include additional checks for ownership, ordering and resource limits.

## [0.1.1] - 2026-12-08

### Changed

- The setup wizard resumes interrupted model and runtime artifact downloads and verifies completed files. Online sources now support browsing a catalog or chapter, previewing pages, and tracking import failures per page.
- Studio loads the selected page and its visible image layers independently. Bubble drafts survive page switches and failed saves during the current session. `Ctrl+Enter` saves the edited bubbles on the current page together.
- Full-page API edits now require the `base_revision` returned by the page DOM endpoint. A stale save returns HTTP 409. Studio reloads the saved page and retains local bubble drafts for review and retry.

### Fixed

- Deleting pages or works during an import preserves restoration layers referenced by other pages. Online import jobs release completed page images after persistence.
- CPU text detection avoids long stalls on x86 processors when model activations fall into the subnormal floating-point range.
- Archive import and export preserve distinct page filenames and webtoon slice order. Partial exports report skipped or failed pages.
- The Windows installer uses Restart Manager to handle files in use during upgrades. Installing or uninstalling one copy no longer kills daemons belonging to other copies.

## [0.1.0] - 2026-12-07

First public desktop release of **Prism-T**.

### Added

- **Native Windows Desktop Release (`Prism-T.exe`) & Installer (`Prism-T-0.1.0-Setup.exe`)**
  - Multi-resolution brand icon (`assets/prism-t.ico`) embedded in executables, window/taskbar, Start Menu/Desktop shortcuts, and Windows Apps & Features.
  - `WIN32` GUI subsystem binary with zero stray console window on double-click, Windows PE `0.1.0.0` version metadata, and automatic silent local `prismtd` lifecycle management (Job Object cleanup on exit).
  - Clean separation between read-only install directory and writable user data directory (`%LOCALAPPDATA%\Prism-T` when installed; `./data` preserved in source checkouts).
  - Standard Inno Setup installer (Simplified Chinese & English) bundling app-local MSVC runtime DLLs and standalone `uv.exe`, plus a portable `.zip` release and `SHA256SUMS.txt`.
- **In-App Runtime & Visual Model Setup Manager**
  - New `/api/v1/setup/status`, `/api/v1/setup/install`, and `/api/v1/setup/cancel` endpoints plus Desktop Studio setup cards to install an isolated Python engine runtime (CPU or NVIDIA CUDA) and download SHA-256-verified visual model weights (`Comic Text Detector`, `AnimeMangaInpainting LaMa`, `manga-ocr-nar-small`) with live byte/rate progress, cancel support with Windows Job Object cleanup, Python cache reuse, and optional CN mirror acceleration.
  - `prismtd serve` starts cleanly even before the Python engine runtime is installed, allowing guided setup directly inside the desktop app.
- **About & Update Check Dialog**
  - New **关于 Prism-T / About** modal displaying `v0.1.0`, live GitHub release update check (`/api/v1/update/check`), clickable links to Releases, GitHub repository, and Issues, plus open-source credits (`Etch 0.1.3`, `Inlay 0.1.3`, `SDL3`, `HarfBuzz`, `SQLite`, and visual models).
- **Typography Matching & Non-Destructive `keep_original` Controls**
  - Continuous OpenType variable-font weight calibration (`100..900` `wght`) solved from source Coarea stroke width (`StyleSpec.font_weight`), topological fill-vs-outline color separation, border-clipped shout-bubble sizing, and vertical emphasis quotes (`〝...〟`) with two-character TCY (`??`, `!?`, `!!`).
  - Canonical Unicode Hanzi-variant equivalence (`hanzi_variants.txt`) to automatically preserve already-readable surface text (such as `第13話` -> `第13话`) and reject non-comic browser UI chrome with bit-exact `L_inf == 0` preservation.
  - Desktop Studio bubble inspector controls for **Keep Original (Skip)** (`keep_original`) and continuous **Weight** override (`font_weight`, with Auto reset), plus canvas and node-chip indicators.
- **Production Workflow Improvements**
  - Pure `Z0` clean-plate inspection view (`/api/v1/pages/{id}/clean`) on the canvas toolbar.
  - Page-level Undo / Redo (`Ctrl+Z`, `Ctrl+Shift+Z` / `Ctrl+Y`) for bubble edits, box moves/resizes, additions, and deletions.
  - Folder import via native folder picker and folder drag-and-drop with immediate preview.
  - Complete export flows: single-page PNG, layered PSD, batch work PNG folder export, and partial-work CBZ export (`?skip_incomplete=1`).
  - Built-in mainstream LLM provider presets (OpenAI, DeepSeek, Google Gemini, OpenRouter, SiliconFlow, Ollama), HTTP/SOCKS5 proxy support (`PRISM_T_PROXY_URL`), and 4-tab Settings modal with concurrency controls.
  - Narrative glossary/character delete endpoints and character relation creation UI.
  - Bubble inspector controls for outline color, bubble kind, reading-order step, font size override, font weight override, and keep-original toggle.

### Changed

- Upgraded desktop UI foundation to `Etch 0.1.3` and `Inlay 0.1.3` with native Chinese/English context menu localization (`set_locale` / `set_ui_strings`).
- Removed internal UI framework telemetry and debug controls (`ETCH GPU SLOT`, Draw Call / Frame Arena bars, `F12 Inspector`, `direct3d12 · DC` status text, and prominent demo button) from the product workspace; replaced with a user-focused Page Quality view.
- Moved low-level daemon endpoint/token settings into a collapsible Advanced Connection section.
- Parallelized single-page engine layout operators and backend pipeline stages, and deferred LaMa behind fast CPU clean-plate paths.
- Made `Prism-T.exe` start hidden until the first GPU frame is rendered, moved local `prismtd` probing and startup off the UI thread with fast non-blocking TCP pre-check, and deferred Quality TSX surface creation until the Quality tab is opened.

### Fixed

- Preserved exact original bubble foreground and outline colors during text edits instead of quantizing custom colors onto fixed presets.
- Fixed the `"comic"` vs `"comic_sans"` font category mismatch so Comic lettering no longer silently falls back to Gothic.
- Fixed `engine/prism_t_engine/models.py` hardcoded source-relative model path to honor `PRISM_T_MODELS_DIR` and `PRISM_T_DATA_DIR`.
- Fixed Windows engine child process spawning to suppress flashing console windows (`CREATE_NO_WINDOW`) and clean up child process trees via Windows Job Objects.
- Fixed startup black-screen delay caused by showing the window before first-frame presentation and synchronous WinHTTP loopback probe retries on closed ports.
- Fixed light-theme tooltip contrast, WinHTTP SSE small-frame read stalls, and canvas scan-overlay scoping.
