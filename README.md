# EZscreenshot

**English** | [简体中文](README_CN.md)

> [!IMPORTANT]
> **🚧 Status: Under Active Development (Work in Progress)**
> `EZscreenshot` is currently in early active development. Core screenshot, annotation, floating pin, and offline OCR workflows are functional, while UI details, configuration keys (`ezscreenshot.ini`), and extended features are still evolving. Bug reports, suggestions, and pull requests are welcome.

A lightweight, low-footprint Snipaste-like screenshot, floating pin, and offline `PP-OCRv5` text recognition utility for Windows, written in **pure C11** (`Win32 API` + `GDI+ Flat API` + `DWM` + on-demand `ONNX Runtime C API`). Single portable executable (~300 KB) with zero C++ or GUI framework overhead.

---

## Features

- **Ultra-Low Resource Footprint**
  - Runs quietly in the system tray with minimal idle memory usage; large screen capture buffers are freed immediately when snipping finishes.
  - `onnxruntime.dll` and `PP-OCRv5` models are **lazy-loaded on demand** only when OCR is triggered (`DisableCpuMemArena` + `allow_spinning=0`), and automatically unloaded with working-set trimming (`SetProcessWorkingSetSize`) after an idle timeout (default: 20s, configurable to immediate unload).
- **Interactive Screen Capture & Pixel Loupe**
  - Multi-monitor & `Per-Monitor V2` DPI-aware 1:1 physical pixel capture.
  - **Smart Window & Control Detection**: Automatically highlights windows and child controls under the cursor (`Tab` cycles through *Control / Window / Monitor* levels) while filtering cloaked DWM surfaces and fullscreen GPU/system overlays.
  - **Adjustable Confirmation Workflow**: Clicking a window or dragging a box enters an adjustable selection state — drag any of the **4 borders**, **top/bottom grip pills**, or **corner/side anchors** to fine-tune bounds, or nudge by `1px` / `10px` with arrow keys.
  - **25×13 Wide Pixel Magnifier & Color Picker**: Real-time pixel grid, coordinates, dimensions, and color value (`C` copies color, `Shift` toggles `#RRGGBB` / `rgb(r, g, b)`, `Alt` summons loupe anytime).
- **Dark Floating Toolbar, Vector Annotations & Dual-Mode Mosaic**
  - Compact-corner dark obsidian floating toolbar (drag the left 2×3 six-dot grip; double-click grip to reset anchor; auto-hides while resizing bounds).
  - Built-in tools: **Rectangle, Ellipse, Tapered Arrow, Smooth Brush, Highlighter, Mosaic (both QQ/WeChat-style Freehand Brush Mosaic and Box Mosaic), Text, and Auto-Incrementing Step Badges (`1, 2, 3...`)**.
  - 8 color swatches, 3 stroke/font sizes, live brush radius ring cursor, `Shift` geometry constraints, and full Undo/Redo (`Ctrl+Z` / `Ctrl+Y`).
- **Floating Pin Windows (`F3`)**
  - Pin screenshots directly in place (`Ctrl+T` / `F3`), or paste clipboard images, copied image files (`CF_HDROP`), color codes (auto-rendered color swatch cards), and plain text notes; drag-and-drop image files onto pins.
  - Cursor-anchored mouse-wheel zoom (`10%–500%`), `Ctrl+Wheel` opacity adjustment, double-click `62×62` thumbnail mode, `90°` rotation (`1` / `R`), horizontal/vertical flip (`H` / `V`), pixel color sampling (`C`), and **mouse click-through mode** (`Ctrl+Shift+X`).
- **Offline `PP-OCRv5` Text Recognition (`O`)**
  - Pure-C integration with `PaddlePaddle/PP-OCRv5_mobile_det_onnx` & `PP-OCRv5_mobile_rec_onnx` (DBNet post-processing + CTC greedy decoding) supporting mixed Chinese, English, digits, and symbols.
  - Press `O` during capture or on any floating pin window to recognize text asynchronously in an editable popup (copy text, convert text into a pinned note card, or free OCR memory in one click).
  - Automatically prompts to download missing ONNX model files (~21 MB) from HuggingFace into `models/` on first use.

---

## Default Shortcuts

| Context | Shortcut | Action |
| :--- | :--- | :--- |
| **Global** | `F1` / `Ctrl+Alt+A` | Start screen capture |
| **Global** | `F3` | Pin clipboard image / file / color / text to screen |
| **Global** | `Ctrl+Shift+X` | Toggle mouse click-through on pin window |
| **Global** | `Ctrl+Shift+H` | Hide / show all floating pin windows |
| **Snipping** | `Tab` | Cycle auto-detect depth (*Control / Window / Monitor*) |
| **Snipping** | `C` / `Shift` | Copy pixel color / toggle `#HEX` vs `RGB` |
| **Snipping** | `Arrow` / `WASD` | Move selection `1px` (`Ctrl`: `10px`, `Shift`: right/bottom edge, `Alt`: left/top edge) |
| **Snipping** | `Ctrl+Z` / `Ctrl+Y` | Undo / Redo annotation |
| **Snipping** | `O` / `Ctrl+T` / `Ctrl+S` | Run OCR / Pin selection / Save to file |
| **Snipping** | `Enter` / Double-Click / `Esc` | Copy selection & finish / Cancel |
| **Pin Window** | `Wheel` / `Ctrl+Wheel` | Zoom (`10%–500%`) / Adjust opacity |
| **Pin Window** | Double-Click / `Space` | Toggle compact thumbnail / Reset transform |
| **Pin Window** | `1` (`R`) / `H` / `V` / `O` | Rotate `90°` / Flip H / Flip V / Run OCR |

---

## Project Structure

```text
.
├── src/
│   ├── app.h / main.c              # Entry point, DPI setup, INI config, tray & global hotkeys
│   ├── capture.h / capture.c       # Virtual screen DIB capture & DWM window/control detection
│   ├── snip_ui.h / snip_ui.c       # Fullscreen snipping overlay, HUD loupe & Porcelain toolbar
│   ├── annotate.h / annotate.c     # Vector annotations, brush/box mosaic & undo/redo stack
│   ├── image_io.h / image_io.c     # DIB/GDI+ codecs, multi-format clipboard & text/color cards
│   ├── pin_ui.h / pin_ui.c         # Per-pixel alpha layered floating pin windows
│   ├── ocr.h / ocr.c / ocr_ui.c    # Lazy-loaded ONNX Runtime PP-OCRv5 engine & result viewer
│   ├── settings_ui.h / settings_ui.c # Native Win32 settings dialog
│   └── onnxruntime_c_api.h         # ONNX Runtime C API header
├── res/
│   ├── EZscreenshot.ico            # Multi-resolution application icon
│   ├── app.manifest                # PerMonitorV2 DPI & Common Controls v6 manifest
│   └── app.rc                      # Win32 resource script
├── tests/
│   ├── test_core.c                 # Core unit & Win32 interactive snipping lifecycle tests
│   └── test_ocr.c                  # PP-OCRv5 accuracy & working-set unload tests
└── Makefile                        # MinGW-w64 C11 build & test rules
```

---

## Build & Test

### Prerequisites
- Windows 10 / 11 (x64)
- MinGW-w64 toolchain (`gcc`, `windres`, `mingw32-make`)
- *(Optional, for OCR)* `onnxruntime.dll` (`>= 1.14`, present in Windows `System32` on Win11 or placed alongside `EZscreenshot.exe`); `PP-OCRv5` models in `models/` are auto-downloaded on first OCR trigger if absent.

### Compile
```powershell
mingw32-make
```
Produces the standalone `EZscreenshot.exe` binary.

### Run Automated Tests
```powershell
mingw32-make test
```

---

## Roadmap (WIP)

- [ ] Annotation hit-testing for post-placement text/shape re-editing
- [ ] Scrolling / long-window capture
- [ ] Custom filename templates and auto-save history folder
- [ ] Multi-language UI string localization (currently Chinese UI labels)
