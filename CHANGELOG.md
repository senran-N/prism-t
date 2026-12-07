# Changelog

All notable changes to Prism-T are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.0] - 2026-12-07

First public desktop release of **Prism-T**.

### Added

- **Native Windows Desktop Release (`Prism-T.exe`) & Installer (`Prism-T-0.1.0-Setup.exe`)**
  - Multi-resolution brand icon (`assets/prism-t.ico`) embedded in executables, window/taskbar, Start Menu/Desktop shortcuts, and Windows Apps & Features.
  - `WIN32` GUI subsystem binary with zero stray console window on double-click, Windows PE `0.1.0.0` version metadata, and automatic silent local `prismtd` lifecycle management (Job Object cleanup on exit).
  - Clean separation between read-only install directory and writable user data directory (`%LOCALAPPDATA%\Prism-T` when installed; `./data` preserved in source checkouts).
  - Standard Inno Setup installer (Simplified Chinese & English) bundling app-local MSVC runtime DLLs and standalone `uv.exe`, plus a portable `.zip` release and `SHA256SUMS.txt`.
- **In-App Runtime & Visual Model Setup Manager**
  - New `/api/v1/setup/status` and `/api/v1/setup/install` endpoints plus Desktop Studio setup cards to install an isolated Python engine runtime (CPU or NVIDIA CUDA) and download SHA-256-verified visual model weights (`Comic Text Detector`, `AnimeMangaInpainting LaMa`, `manga-ocr-nar-small`) with live progress.
  - `prismtd serve` now starts cleanly even before the Python engine runtime is installed, allowing guided setup directly inside the desktop app.
- **About & Update Check Dialog**
  - New **关于 Prism-T / About** modal displaying `v0.1.0`, live GitHub release update check (`/api/v1/update/check`), clickable links to Releases, GitHub repository, and Issues, plus open-source credits (`Etch 0.1.3`, `Inlay 0.1.3`, `SDL3`, `HarfBuzz`, `SQLite`, and visual models).
- **Production Workflow Improvements**
  - Pure `Z0` clean-plate inspection view (`/api/v1/pages/{id}/clean`) on the canvas toolbar.
  - Page-level Undo / Redo (`Ctrl+Z`, `Ctrl+Shift+Z` / `Ctrl+Y`) for bubble edits, box moves/resizes, additions, and deletions.
  - Folder import via native folder picker and folder drag-and-drop.
  - Complete export flows: single-page PNG, layered PSD, batch work PNG folder export, and partial-work CBZ export (`?skip_incomplete=1`).
  - Built-in mainstream LLM provider presets (OpenAI, DeepSeek, Google Gemini, OpenRouter, SiliconFlow, Ollama) and HTTP/SOCKS5 proxy support (`PRISM_T_PROXY_URL`) across LLM, online sources, and model downloads.
  - Narrative glossary/character delete endpoints and character relation creation UI.
  - Bubble inspector controls for outline color, bubble kind, reading-order step, and font size override.

### Changed

- Upgraded desktop UI foundation to `Etch 0.1.3` and `Inlay 0.1.3` with native Chinese/English context menu localization (`set_locale` / `set_ui_strings`).
- Removed all internal UI framework telemetry and debug controls (`ETCH GPU SLOT`, Draw Call / Frame Arena bars, `F12 Inspector`, `direct3d12 · DC` status text, and prominent demo button) from the product workspace; replaced with a user-focused Page Quality view.
- Moved low-level daemon endpoint/token settings into a collapsible Advanced Connection section.

### Fixed

- Preserved exact original bubble foreground and outline colors during text edits instead of quantizing custom colors onto fixed presets.
- Fixed the `"comic"` vs `"comic_sans"` font category mismatch so Comic lettering no longer silently falls back to Gothic.
- Fixed `engine/prism_t_engine/models.py` hardcoded source-relative model path to honor `PRISM_T_MODELS_DIR` and `PRISM_T_DATA_DIR`.
- Fixed Windows engine child process spawning to suppress flashing console windows (`CREATE_NO_WINDOW`).
