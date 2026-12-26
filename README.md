- [ ] # EZscreenshot

    **English** | [简体中文](README_CN.md)

    > [!IMPORTANT]
    > **🚧 Project Status: Work in Progress**
    > `EZscreenshot` is currently in an early stage of development. The core screenshot, region fine-tuning, vector annotation/mosaic, desktop pin, and offline OCR main workflows are already usable, but UI details, configuration items, and extended features are still being iterated on.

    A lightweight, low-footprint screenshot, desktop pin, and offline text recognition tool written in **pure C**, aiming to replicate QQ/WeChat screenshot functionality with a vectorized approach.

    ---

    ## Features

    - **Ultra-low memory usage and zero idle background activity**
      - Uses virtually no CPU while resident in the system tray; immediately destroys all full-screen bitmap buffers and trims the working set when exiting the screenshot overlay.
      - `onnxruntime.dll` and `PP-OCRv5` models are **lazily loaded on demand**: the inference engine is not loaded at all unless OCR is triggered (zero inference memory footprint); recognition uses a spin-free thread configuration (`allow_spinning=0`) and disables memory pool retention (`DisableCpuMemArena`), and after an idle timeout (default 20 seconds, configurable to release immediately after recognition) it automatically unloads the session and calls `SetProcessWorkingSetSize` to compress physical memory to within a few MB.
    - **Smart window detection and adjustable region screenshot**
      - Supports multi-monitor virtual desktops and `Per-Monitor V2` 1:1 physical-pixel accurate capture on high-DPI displays.
      - **Automatic window and child control detection**: moving the mouse automatically identifies window and child control boundaries (press `Tab` to switch between "control level / window level / monitor"), automatically filtering out DWM Cloaked hidden windows and full-screen transparent overlay layers from GPUs/system.
      - **Select first, then fine-tune to confirm**: after clicking a window or releasing a drag selection, it enters an adjustable confirmation state, where you can drag **any of the four borders, the upper/lower rounded capsule handles, or the eight-direction dot anchors** to adjust the region in real time; arrow keys/`WASD` are also supported for `1px` / `10px` pixel-level boundary fine-tuning.
      - **25×13 wide pixel magnifier and color picker**: displays the pixel grid, screen coordinates, selection size, and color value in real time; press `C` to copy the color value, press `Shift` to toggle between `#RRGGBB` / `rgb(r, g, b)` formats, and after selection you can also hold `Alt` to bring up the magnifier at any time.
    - **Black draggable toolbar, vector annotation, and dual-mode mosaic**
      - Black small rounded floating toolbar and property sub-bar: the left side has a **2×3 six-dot drag handle** (supports freely dragging the toolbar position, **double-click the handle to reset**; automatically hides during selection dragging to avoid occlusion).
      - Built-in **rectangle, ellipse, gradient vector arrow, smooth brush, semi-transparent highlighter, mosaic redaction (supports QQ/WeChat-style "paint brush" and "rectangle selection" dual modes, with grid deduplication and no ghosting), text input, and auto-incrementing numbered circle stamps (`1, 2, 3...`)**.
      - Supports an 8-color palette, 3 thickness/font-size levels, real-time dual-ring brush/mosaic radius indicator, hold `Shift` for regular shapes/45° constraints, and unlimited undo (`Ctrl+Z`) / redo (`Ctrl+Y`).
    - **Desktop floating pin (`F3`)**
      - **Multi-source pinning**: supports pinning a screenshot in place as a pin (`Ctrl+T` / `F3`), or directly pinning images from the clipboard, image files copied from Explorer (`CF_HDROP`), color codes (automatically rendered as a color swatch card), and plain text (automatically rendered as a text sticky-note card) to the desktop; supports dragging image files in.
      - **Rich interactions**: left-click drag to move, mouse wheel to zoom centered on the cursor (`10%–500%`), `Ctrl+wheel` to adjust opacity, double-click to toggle a `62×62` mini thumbnail, `1` / `R` to rotate `90°`, `H` / `V` to flip horizontally/vertically, `C` to pick a pixel color from the pin, and **mouse-through mode** (`Ctrl+Shift+X`, so it doesn't block clicks when tracing or comparing references).
    - **Offline `PP-OCRv5` text recognition (`O`)**
      - Pure C integration of `PaddlePaddle/PP-OCRv5_mobile_det_onnx` and `PP-OCRv5_mobile_rec_onnx` (with built-in pure C DBNet connected-component post-processing and CTC decoding), supporting offline recognition of mixed Chinese/English, numbers, and symbols.
      - Click OCR in the screenshot toolbar (or press `O`), or press `O` on any pin, to asynchronously recognize in the background and pop up an editable result window, supporting one-click copy, conversion to a desktop text pin, or manual release of OCR memory.
      - If the local `models/` directory is missing model files (about 21 MB), the first trigger prompts and automatically downloads the required models and dictionaries from HuggingFace.

    ---

    ## Default Shortcuts

    | Context           | Shortcut                                 | Description                                                  |
    | :---------------- | :--------------------------------------- | :----------------------------------------------------------- |
    | **Global**        | `F1` / `Ctrl+Alt+A`                      | Start screenshot (double-clicking the program or left-clicking the tray icon also triggers it) |
    | **Global**        | `F3`                                     | Pin clipboard image / file / color code / text to the desktop |
    | **Global**        | `Ctrl+Shift+X`                           | Toggle mouse-through for floating pins (or restore all mouse-through pins) |
    | **Global**        | `Ctrl+Shift+H`                           | Hide / show all floating pins                                |
    | **In screenshot** | `Tab`                                    | Switch auto-detection granularity (control level / window level / monitor) |
    | **In screenshot** | `C` / `Shift`                            | Copy the color value under the cursor / toggle `#HEX` and `RGB` formats |
    | **In screenshot** | `Arrow keys` / `WASD`                    | Move selection by `1px` (`Ctrl` `10px`, `Shift` adjusts bottom-right edge, `Alt` adjusts top-left edge) |
    | **In screenshot** | `Ctrl+Z` / `Ctrl+Y`                      | Undo / redo the previous annotation or mosaic                |
    | **In screenshot** | `O` / `Ctrl+T` / `Ctrl+S`                | OCR the selected text / convert to desktop pin / save image file |
    | **In screenshot** | `Enter` / double-click selection / `Esc` | Finish and copy to clipboard / cancel and exit               |
    | **Pin window**    | `Wheel` / `Ctrl+Wheel`                   | Zoom centered on cursor (`10%–500%`) / adjust opacity        |
    | **Pin window**    | `Double-click` / `Space` (`0`)           | Toggle mini thumbnail mode / reset zoom and rotation         |
    | **Pin window**    | `1` (`R`) / `H` / `V` / `O`              | Rotate `90°` clockwise / flip horizontally / flip vertically / OCR text |

    ---

    ## Directory Structure

    ```text
    .
    ├── src/
    │   ├── app.h / main.c              # Program entry, DPI initialization, INI config, tray and global hotkeys
    │   ├── capture.h / capture.c       # Multi-monitor virtual desktop DIB capture and DWM window/child control detection
    │   ├── snip_ui.h / snip_ui.c       # Full-screen screenshot interaction state machine, pixel magnifier, and porcelain-white floating toolbar
    │   ├── annotate.h / annotate.c     # Vector shape annotation, paint/box dual-mode mosaic, and undo/redo stack
    │   ├── image_io.h / image_io.c     # Bitmap codec, multi-format clipboard read/write, and color swatch/text card rendering
    │   ├── pin_ui.h / pin_ui.c         # Per-Pixel Alpha layered floating pin window system
    │   ├── ocr.h / ocr.c / ocr_ui.c    # On-demand ONNX Runtime PP-OCRv5 inference engine and result popup
    │   ├── settings_ui.h / settings_ui.c # Native Win32 settings panel
    │   └── onnxruntime_c_api.h         # ONNX Runtime C API header
    ├── res/
    │   ├── EZscreenshot.ico            # Multi-resolution application icon
    │   ├── app.manifest                # PerMonitorV2 DPI and Common Controls v6 manifest
    │   └── app.rc                      # Win32 resource script
    ├── tests/
    │   ├── test_core.c                 # Core algorithm and real Win32 mouse screenshot lifecycle regression tests
    │   └── test_ocr.c                  # PP-OCRv5 recognition accuracy and unload memory reclamation tests
    └── Makefile                        # MinGW-w64 C11 build and test scripts
    ```

    ---

    ## Build and Test

    ### Dependencies
    - Windows 10 / 11 (x64)
    - MinGW-w64 toolchain (`gcc`, `windres`, `mingw32-make`)
    - *(Optional, for OCR)* `onnxruntime.dll` (`>= 1.14`; Windows 11 usually ships it in `System32`, or you can place it in the program directory); if the `PP-OCRv5` model files under `models/` do not exist, they can be downloaded automatically the first time OCR is triggered.

    ### Build

    ```powershell
    mingw32-make
    ```
    After the build completes, a single-file `EZscreenshot.exe` is generated in the root directory.

    ### Run automated tests
    ```powershell
    mingw32-make test
    ```

    ---

    ## Roadmap (WIP)

    - [ ] Re-selection, drag-move, and text re-editing of already-committed annotation objects
    - [ ] Scrolling screenshot (long screenshot) feature
    - [ ] Custom auto-save path and file naming templates
    - [ ] Multi-language UI text switching support
