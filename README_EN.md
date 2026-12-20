<p align="center">
  <img src="assets/prism-t-256.png" width="96" height="96" alt="Prism-T logo" />
</p>

<h1 align="center">Prism-T</h1>

<p align="center">
  <a href="README.md">中文</a> | English
</p>

<p align="center">
  <a href="https://github.com/senran-N/prism-t/releases/tag/v0.2.0"><img src="https://img.shields.io/badge/Release-v0.2.0-5B50F0?style=flat-square" alt="Release v0.2.0" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-10B981?style=flat-square" alt="License GPL-3.0" /></a>
  <img src="https://img.shields.io/badge/Platform-Windows%20x64-00B4D8?style=flat-square" alt="Platform Windows x64" />
  <a href="https://linux.do/"><img src="https://img.shields.io/badge/Community-LINUX%20DO-1D1A4A?style=flat-square" alt="LINUX DO Community" /></a>
</p>

Prism-T is a local-first localization and typesetting pipeline for Japanese manga, vertical webtoons, and Western comics. Each page is modeled as a reversible `Comic DOM` separating the restored clean plate (`Z0`), localized typography (`Z1`), and foreground occluders (`Z2`), preserving unmasked original pixels bit-for-bit (`L_inf == 0`), paired with a native GPU Desktop Studio and multi-layer `.psd` / `.cbz` export.

---

## Key Capabilities

- **Read and Translate**: switch workspaces with `Ctrl+1` / `Ctrl+2`. Read from your shelf, search your own sources in parallel, or open images, folders and CBZ/ZIP files with `Ctrl+O`. Choose single pages, spreads or continuous scrolling. Search is local until you add catalogs or JavaScript plugins under Read → Sources. Import TTF/OTF faces in the translation inspector. [Reader and plugin guide (Chinese)](docs/reader-and-sources.md).

- **Scale-Invariant Preflight & Seamless Webtoon Stitching**
  - Estimates image noise $\hat{\sigma}_n$ via 2D Haar wavelet lower-quartile MAD and classifies layout profiles (`manga_rtl`, `webtoon_vertical`, `comic_ltr`) from image statistics.
  - Tests vertical slice seams for split bubbles or lettering, stitches active strips into continuous virtual canvases, and slices rendered results back to exact original offsets.

- **Closed-Form Stroke Matting & Multi-Layer Outline Erasure**
  - Combines Comic Text Detector segmentation, exterior background-ring contrast, and topological outer-rim recovery to erase double-outlined lettering across dark panels and colored artwork without margin bleed.
  - Separates Kanji and Furigana (`ルビ` / `義訓ルビ`) via 2-GMM BIC selection and rectifies curved text ridges with Bookstein Thin-Plate Splines (TPS).

- **Multi-Path Clean-Plate Solver (`Z0`) & 4D Optical Compositing**
  - Routes each region across cross-edition optical-flow fusion (`CLAHE + SIFT + USAC_MAGSAC + DIS`), Laplace harmonic fill, 2D FFT crystal halftone reconstruction (Fisher's $g$-test), Weickert anisotropic diffusion, and masked-only native FFT LaMa (deferred past fast CPU paths).
  - Modifies only recorded text-mask pixels and never passes full pages through VAE or diffusion re-encoders.
  - Supports inverse semi-transparent unmixing, `Z2` foreground occluder re-application, and intrinsic illumination shading (`Albedo × Shading`).

- **Stroke-Calibrated Typography, SDF Typesetting & Non-Destructive `keep_original`**
  - Computes exact Euclidean Signed Distance Fields (SDF) inside bubbles and solves contour-hugging line breaks with generalized Knuth-Plass dynamic programming, JIS X 4051 / GB/T 15834 Kinsoku rules, vertical emphasis quotes (`〝...〟`), two-character TCY (`??`, `!?`, `!!`), and paired `Gikun Ruby`.
  - Calibrates continuous OpenType variable-font weights (`100..900` `wght`) from source Coarea stroke width and separates interior fill from outline halos topologically to prevent color inversion on dark artwork.
  - Uses canonical Unicode Hanzi-variant equivalence (`hanzi_variants.txt`) to skip already-readable surface text (such as `第13話` for Chinese targets) and exclude non-comic browser UI chrome, with per-node `keep_original` preservation (`L_inf == 0`).

- **Context-Aware Narrative Compiler & Concurrent Resumable Batching**
  - Supports vision-grounded compilation (annotated page overview + native-resolution crop sheet) and OCR text mode with strict JSON Schema validation and digit/masking-symbol conservation.
  - Persists cross-chapter character persona clusters (64D cosine re-ID), directed honorific relation graphs, and work glossaries in SQLite WAL.
  - Supports constant-memory streaming directory translation (`--stream --resume --continue-on-error`), parallelized single-page operators, concurrent workers (`PRISM_T_CONCURRENCY`), optional reasoning effort (`PRISM_T_LLM_REASONING_EFFORT`), and visual audit (`PRISM_T_LLM_VISION_AUDIT`).

- **Native GPU Desktop Studio (`Prism-T.exe`) & Multi-Format Export**
  - Built in C++20 on `Etch 0.3.1`, `Inlay 0.3.1`, and `SDL3` with drawable frame submission after the window opens, asynchronous non-blocking local `prismtd.exe` startup, and Windows Job Object process-tree cleanup on exit.
  - Provides bookshelf management, folder and `.cbz` drag-and-drop import with instant preview, Raw / Final / Clean `Z0` / Split / Optical Diff views, Undo/Redo, bubble inspector (**Keep Original**, Font Size, continuous **Weight**, original color preservation, reading-order step), 4-tab Settings with built-in LLM presets, guided in-app runtime/model setup (live progress, cancel cleanup, optional CN mirrors), and About/Update checks.
  - Encodes native Adobe Photoshop `.psd` v1 files in pure Go (PackBits RLE + UTF-16BE `8BIMluni` layer names) ordered as `00_Original_Raw` -> `01_Restored_Clean_Z0` -> `02..N_Node_Z1` -> `99_Foreground_Occluders_Z2`, plus single-page PNG, batch folder PNG, and `.cbz` export.

### Scope & Non-Goals

- **Honest Translation Backend Boundary**: Prism-T contains no hardcoded translation lookup tables or fake offline translations (`hanzi_variants.txt` is strictly single-character script-variant equivalence for skip detection). End-to-end semantic translation requires an OpenAI-compatible Chat Completions endpoint supporting strict `response_format.type=json_schema`. Without one, run `--analyze-only` for visual de-rendering, clean-plate restoration, and layered `.psd` export.
- **Single-Node Local Architecture**: State is stored in local SQLite WAL (`prism_t.db`) and the Python operator service runs on loopback `127.0.0.1:18775`, designed for single-workstation execution.
- **Automated Quality Limits**: Ultra-thin handwritten SFX missed by detectors, extreme occlusions, and nuanced literary polishing may still benefit from Desktop Studio edits or layered `.psd` finishing.

---

## Architecture

```text
[CLI / Prism-T Desktop] ---> prismtd (Go, CGO_ENABLED=0, :3090) ---> SQLite WAL (prism_t.db)
                              |---> OpenAI-Compatible LLM Endpoint (Narrative Compiler & Audit)
                              |---> Native Multi-Layer PSD v1 & Seamless CBZ Exporter
                              |
                              v  HTTP loopback (127.0.0.1:18775, auto-supervised)
                        prism-t-engine (Python, FastAPI / SciPy / OpenCV / ONNX / PyTorch)
                              |---> Scale-Invariant Preprocessor & Webtoon Seam Stitcher
                              |---> CTD + Closed-Form Matting + Outer-Rim Shell Recovery + TPS OCR
                              |---> Multi-Path Z0 Clean-Plate Solver (Flow / Laplace / FFT / PDE / LaMa)
                              +---> 4D Optical Unmixing (Alpha / Z2 / Shading) + SDF Knuth-Plass Typesetter
```

---

## Download & Quick Start

### Windows Desktop Release (Recommended)

Download the `v0.2.0` packages from [GitHub Releases (`v0.2.0`)](https://github.com/senran-N/prism-t/releases/tag/v0.2.0):

| Asset | Purpose |
| --- | --- |
| `Prism-T-0.2.0-Setup.exe` | Windows 10/11 (x64) installer (Simplified Chinese & English wizard, app-local MSVC CRT, standalone `uv.exe`) |
| `Prism-T-0.2.0-win64-portable.zip` | Portable x64 archive (extract and launch `Prism-T.exe`) |
| `SHA256SUMS.txt` | SHA-256 verification checksums |

First-run workflow:

1. Run the installer and launch **Prism-T**. The app manages `prismtd.exe` silently in the background and stores user data under `%LOCALAPPDATA%\Prism-T`.
2. Click **Initialize Now** in the Welcome screen or **Settings** to create the isolated Python runtime (NVIDIA CUDA or CPU) and download SHA-256-verified visual model weights. Enable **CN Mirror** when needed for faster PyPI, PyTorch, and Hugging Face downloads.
3. Select a built-in LLM preset in **Settings -> Model & AI**, enter your API key (plus optional HTTP/SOCKS5 proxy), and drop a manga folder or `.cbz` onto the window.

### Translate a page

Choose **Edit translation** on the shelf or **Edit page** in the reader. Use **Recognize box** for a single selection or **Fill N missing** to process empty boxes in reading order. The latter skips existing translations and boxes marked **Keep Original**. Each box is saved before the next one starts. If a save fails and a draft remains, review it and press **Ctrl+Enter** to save without calling the model again. Save drafts before closing the app.

Recognition sends image context to the configured provider. Enable **Use visual context** and choose a vision-capable model. Press **1** to see the full result or **4** to compare it with the original.

### Preview text and color

Edit the translation or drag a size or spacing slider to see an immediate estimate on the canvas. When you pause, the typesetter replaces it with a preview of the saved result. **Fit to** shows the actual size if the requested size would overflow the bubble. Compare **Saved** and **Draft**, or choose **Reset style** to keep your text and undo the styling. Press **Ctrl+Enter** to save the page. Previewing does not call the translation model or modify the work.

Choose **Fill** or **Stroke**. Drag the hue strip and color field, enter `#RRGGBB` or `#RRGGBBAA`, or type individual RGBA values from 0 to 255. **Pick** samples the original page; press **Esc** to cancel. **Add** saves a swatch for the current session. Right-click a saved swatch to remove it.

### Desktop Studio Shortcuts

| Shortcut | Action |
| --- | --- |
| `R` / `Esc` | Open reader / return to Studio (`H` hides controls, `F11` toggles fullscreen) |
| `1` / `2` / `3` / `4` / `5` | Stage views: Final / Raw / Clean `Z0` / Split Curtain / Optical Diff (`L_inf`) |
| `B` / `F` / `Z` / `N` / `0` | Bubble boxes / Reading flow / Optical loupe / Draw manual box / Fit zoom |
| `[` / `]` | Previous / Next manga page |
| `Ctrl+Enter` | Commit page drafts and re-render `Z1` |
| `Ctrl+Z` / `Ctrl+Shift+Z` (`Ctrl+Y`) | Undo / Redo page edits |
| `Ctrl+O` / `Ctrl+,` / `Ctrl+K` | Import manga / Open Settings / Open Command Palette |
| `Ctrl+B` / `Ctrl+I` / `Ctrl+J` | Toggle Left Catalog / Right Inspector / Jobs Drawer |
| `Ctrl+Shift+G` / `Ctrl+Shift+L` | Switch Chinese / English UI / Switch Sakuga Paper / Midnight Ink theme |

---

## Building from Source

Requirements: **Go 1.25+**, **Python 3.11+** with [`uv`](https://docs.astral.sh/uv/), and a **C++20 toolchain** (CMake 3.24+, Ninja, Windows x64 Native Tools / `vcvars64.bat`, and sibling `Etch 0.3.1` and `Inlay 0.3.1` repositories). Inno Setup 7 is required to compile the Windows installer.

```powershell
# 1. Install Python vision and math operator dependencies
uv --directory engine sync --extra dev

# 2. Download detection, inpainting, and source OCR weights (SHA-256 verified)
uv --directory engine run python -m prism_t_engine.models

# 3. Build the static CGO-free Go control-plane binary
$env:CGO_ENABLED="0"; go build -ldflags="-s -w" -o prismtd.exe ./cmd/prismtd

# 4. Build the native desktop client (inside Windows x64 Native Tools / vcvars64.bat)
cmake -S desktop -B desktop/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build desktop/build

# 5. Launch Prism-T, or build the 0.2.0 Windows installer and portable ZIP
.\desktop\build\Prism-T.exe
.\scripts\build-release.ps1 -Version 0.2.0
```

> On Linux or macOS, build the control plane with `CGO_ENABLED=0 go build -ldflags="-s -w" -o prismtd ./cmd/prismtd`. If `PRISM_T_ADMIN_TOKEN` is unset on first launch, `prismtd` writes a random admin token to `admin.key` in the user data directory.

### Common CLI Commands

```bash
# Pure visual de-rendering, clean-plate restoration, and layered .psd export (no LLM required)
./prismtd translate --in ./page_01.png --out ./page_01_layered.psd --analyze-only

# End-to-end translation with an OpenAI-compatible vision endpoint
export PRISM_T_LLM_BASE_URL="https://your-openai-compatible-endpoint/v1"
export PRISM_T_LLM_API_KEY="your-api-key"
export PRISM_T_LLM_MODEL="your-vision-model"
export PRISM_T_LLM_VISION="true"
./prismtd translate --in ./raw_chapter.cbz --out ./en.cbz --work "Sample Manga" --chapter "Ch. 01" --lang en

# High-throughput resumable streaming translation for large image directories
export PRISM_T_CONCURRENCY="4"
export PRISM_T_LLM_REASONING_EFFORT="low"
export PRISM_T_LLM_VISION_AUDIT="true"
./prismtd translate --in ./raw_pages --out ./out_localized --work "Sample Manga" --stream --resume --continue-on-error

# Export layered .psd / .cbz or manage work glossary
./prismtd export --page-id 1 --out ./page_01.psd
./prismtd export --work-id 1 --out ./work_01.cbz
./prismtd glossary --work "Sample Manga" --import ./glossary_terms.json
./prismtd stats
```

---

## Documentation

Detailed developer documentation (in Chinese) lives under [`docs/`](docs/), and release notes live in [CHANGELOG.md](CHANGELOG.md):

- **[Getting Started & Build Guide](docs/getting-started.md)**
- **[Architecture & Technical Design](docs/architecture.md)**
- **[CLI & Configuration Reference](docs/cli-and-configuration.md)**
- **[HTTP API Reference](docs/api-reference.md)**

---

## Testing

```bash
# Go static checks, unit tests, and integration tests
CGO_ENABLED=0 go vet ./...
CGO_ENABLED=0 go test -count=1 ./...

# Python operator math-invariant and typography tests
uv --directory engine run pytest -q

# Native desktop client build and unit tests
cmake --build desktop/build --target prismt-desktop prismt_desktop_tests
ctest --test-dir desktop/build --output-on-failure
```

---

## Community & Attribution

### Community

This project participates in and recognizes the [LINUX DO](https://linux.do/) community.

<a href="https://linux.do/">
  <img src="https://ld.xh.do/ld-badge.svg" alt="Recognize LINUX DO Community" width="280" />
</a>

### Models & Open-Source Components

Pretrained weights are downloaded on demand into the local user data directory and are not bundled in this repository:

- [Comic Text Detector](https://github.com/dmMaze/comic-text-detector)
- [AnimeMangaInpainting](https://huggingface.co/dreMaz/AnimeMangaInpainting) (fine-tuned [LaMa](https://github.com/advimman/lama))
- [manga-ocr-nar-small](https://huggingface.co/muscgab/manga-ocr-nar-small) (weights licensed under CC BY-NC-SA 4.0; see downloaded `NOTICE`)

Desktop UI and core components: `Etch 0.3.1`, `Inlay 0.3.1`, `SDL3`, `HarfBuzz`, `SQLite`.

---

## Contributing & Security

- See [CONTRIBUTING.md](CONTRIBUTING.md) for development setup, engineering invariants, and pull request guidelines.
- See [SECURITY.md](SECURITY.md) for security boundaries and vulnerability reporting.

## License

Licensed under the [GNU General Public License v3.0](LICENSE).
