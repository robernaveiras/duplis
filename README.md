# Duplis

![Duplis showing a duplicate group with synchronized frame comparison](docs/screenshot.png)

Exact and similar video duplicate finder for the Omarchy desktop. Finds byte-identical files, re-encoded copies, cut/trimmed clips, intro/outro-shifted videos, letterboxed and mirrored variants, and soundtrack matches — ranks which copy is **Best to keep**, lets you inspect synchronized frames side by side, and cleans up selected files safely to the Trash (or permanently after confirmation).

## Features

- **Multi-stage detection (accuracy first)**:
  - **Exact duplicates**: size grouping + streaming SHA-256.
  - **Temporal visual fingerprinting**: 64-bit AC DCT pHash (plus horizontally mirrored twin), letterbox/pillarbox black-bar auto-crop, YCbCr color histogram, flat-frame filtering, and temporal subsequence offset alignment (`Δt`).
  - **GPU hardware decoding**: distributes FFmpeg NVDEC (`-hwaccel cuda`) across detected NVIDIA GPUs with transparent CPU fallback.
  - **Audio fingerprinting**: temporal Chromaprint (`fpcalc`) or FFmpeg spectral subprint alignment rescues heavily cropped/reframed videos with matching soundtracks.
  - **Local AI verification (optional)**: dynamically loads ONNX Runtime (`libonnxruntime.so`, using CUDA EP when available or multi-threaded CPU) with a compact CLIP vision model (`~/.local/share/duplis/models/clip-vit-b32-vision.onnx`) to verify borderline or heavily edited candidates.
- **Best to keep ranking & auto-selection**: prioritizes most complete content (duration) → highest visual quality (resolution, codec efficiency, bitrate) → largest file size, plus one-click auto-selection rules.
- **Persistent SQLite cache**: skips re-analyzing unchanged videos on future scans (`~/.local/share/duplis/cache.db`).
- **Safe deletion**: moves selected files to the system Trash by default, with optional permanent deletion behind explicit confirmation and a warning if every copy in a group is selected.
- **Synchronized preview**: 4-frame aligned comparison strip with overlap timeline bar and lazy-loaded video preview.
- **Headless CLI**: `duplis scan <folder...> --json` and `duplis cache stats|clear` work without a display.
- **Native Omarchy**: follows the Omarchy theme (light/dark, accent, Hyprland rounding) and language (`en`, `es`, `da`, `ar` RTL) live.

## Keyboard shortcuts

| Key | Action |
| --- | --- |
| `Ctrl+O` | Add folders to scan |
| `Space` | Start scan / toggle file selection |
| `↑` / `↓` or `J` / `K` | Navigate groups or files |
| `Tab` | Switch between groups and files |
| `A` | Auto-select duplicates (keep best) |
| `P` | Preview focused video |
| `O` | Open focused video externally |
| `Delete` | Move selected files to Trash |
| `Shift+Delete` | Delete selected files permanently |
| `R` | Back to scan setup |
| `Ctrl++` / `Ctrl+-` / `Ctrl+0` | Zoom interface in, out, or reset (also `Ctrl + Wheel`) |
| `?` | Show or hide shortcuts |
| `Q` | Quit |

## CLI usage

```bash
duplis scan ~/Videos --json
duplis scan ~/Videos ~/Downloads --min-similarity 80 --ai-all
duplis cache stats
duplis cache clear
```

## Build, test & install

```bash
./bin/build
./bin/test
cmake --install build --prefix ~/.local
```

### Optional GPU CUDA acceleration for local AI verification

Duplis already uses NVIDIA CUDA NVDEC for video decoding out of the box and loads `~/.local/share/duplis/models/clip-vit-b32-vision.onnx` automatically via ONNX Runtime. To run the CLIP verifier on NVIDIA CUDA as well, install Arch's CUDA ONNX Runtime package:

```bash
omarchy-pkg-add onnxruntime-opt-cuda
```

## License

MIT — see [LICENSE](LICENSE). Built from the Omarchy desktop app templates (MIT, David Heinemeier Hansson), with the XDG desktop portal file picker adapted from [Omacut](https://github.com/omacom/omacut).
