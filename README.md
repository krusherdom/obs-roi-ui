# ROI Editor Plus — Encoder Region of Interest for OBS Studio
#### A plugin for encoding nerds.

**ROI Editor Plus** is a maintained fork of [obs-roi-ui](https://github.com/derrod/obs-roi-ui)
by Dennis Sädtler ([original forum resource](https://obsproject.com/forum/resources/encoder-region-of-interest-editor.1904/)),
updated for OBS Studio 32.2+ and heavily extended. All credit for the original concept and
implementation goes to him.

The plugin adds two tools to OBS, accessible via the **Tools** menu:
1. **ROI Editor** — tell the encoder which parts of the frame deserve more (or less) bitrate
2. **Encoder Output Preview** — watch the actual encoded output without going live

Requires **OBS Studio 32.2 or newer** (Windows x64).

## ROI Editor

![ROI Editor tracking a scene item, with the priority heatmap and block histogram](repo/screenshot.png)

Regions of interest tell a supported encoder to spend more bitrate where it matters (a webcam,
gameplay center) and less where it doesn't (static overlays, borders). The preview shows the
resulting priority map, and the histogram underneath counts how many encoder blocks land in each
priority band.

### Region types

- **Manual Region** — draw it straight onto the preview: drag on empty space to create, drag the
  body to move, drag the handles to resize (spinboxes remain for exact values). Optionally
  **pin** it to a scene item so it follows with an offset.

  ![Dragging a manual region with resize handles](repo/screenshot-editing.png)

- **Scene Item Region** — follows a scene item automatically, live, mid-stream — including items
  inside groups, and deactivating while the item is hidden. (Shown in the screenshot above:
  the region tracks a rotated media source, using its bounding box.)
- **Center Focus** — rectangular or elliptical falloff around a configurable center point, with
  independent X/Y radii (lockable) — ideal for first-person games.

  ![Center Focus region with circular shape and X/Y radii](repo/screenshot-centerfocus.png)

- **Image Mask** — a grayscale image drives the ROI: white = full priority, black = none, grays
  scale in 25% steps. The file is watched and re-applied automatically when it changes, so masks
  can be swapped on the fly by scripts or external tools.

  ![Image Mask region using a webcam silhouette mask](repo/screenshot-mask.png)

### Editor features

- Live **priority heatmap** with stepped colors and a **block histogram** showing exactly how
  many encoder blocks fall into each priority bucket (hover for counts)
- **Per-region enable/disable hotkeys** (OBS Settings → Hotkeys) for on-the-fly toggling
- **obs-websocket vendor API** (`obs-roi-ui` vendor: `get_regions`, `set_region_enabled`,
  `toggle_region`, `get_status` + `region_enabled_changed` event) for Stream Deck and scripts
- Per-scene configuration, custom region names, priority ordering
- Output scaling supported (regions map from canvas to output resolution automatically)
- Safety limit (default on) applying at most 250 regions — some encoders misbehave beyond 256

### Encoder support

- NVIDIA NVENC (H.264 / HEVC / AV1)
- AMD AMF (H.264 / HEVC / AV1; negative priorities are ignored by AMF) — see *AMD notes* below
- Intel QSV (H.264 / HEVC / AV1)
- x264

### AMD notes (safe mode)

Using ROI with an AMD AMF encoder has been reported to stop the stream with
`SubmitInput failed: AMF_FAIL` or to freeze OBS on Radeon GPUs (including the RX 9070 XT, OBS 31–32).
The root cause is not confirmed yet; repeated ROI changes mid-encode are suspected to make it worse.
Since 1.3.1, AMD encoders run in **safe mode** by default:

- While live, the **first region set** applied to the AMD encoder is kept until the output stops.
  Later scene switches, tracked scene items and edits take effect the next time the output starts.
- *AMD: live ROI updates (experimental)* in the editor turns live updates back on (at most one
  change every 2 seconds) at your own risk.
- If an output stops with an encoder error while ROI is applied, the plugin clears all regions,
  turns ROI off and shows a notice with a pre-filled **Report on GitHub** button, instead of
  retrying into the same failure.
- If OBS froze or crashed while ROI was applied to an AMD encoder, the next launch shows the same
  notice, turns ROI off and forces safe mode back on.

## Encoder Output Preview

![screenshot](repo/screenshot_preview.png)

The Encoder Output Preview shows the encoded output of your streaming or recording encoder in
near real-time, without going live — the ideal companion to the ROI editor.

- Preview recording and streaming encoders, regardless of whether the outputs are active
- Preview Source can be added to scenes for multiview and projectors
- Compatible with H.264, HEVC, and AV1

## Installation

**Installer (recommended):** download `obs-roi-ui-x.y.z-windows-x64-Installer.exe` from the
[latest release](https://github.com/omegatron/obs-roi-ui/releases/latest) and run it — it finds
your OBS Studio installation automatically.

**Manual (zip):** close OBS, extract `obs-roi-ui-x.y.z-windows-x64.zip` into your OBS install
folder (usually `C:\Program Files\obs-studio`), merging folders when asked.

**Upgrading from the original plugin (1.1.1 or older):** the old DLL cannot load on OBS 32.2+
(it links FFmpeg libraries OBS no longer ships). Installing this version over it replaces the
file; if you ever see a "plugin load error" about `obs-roi-ui.dll` at startup, delete any stale
copy in `C:\Program Files\obs-studio\obs-plugins\64bit\` and reinstall. Your existing regions
are stored in your scene collection and carry over automatically.

## Testing ROI regions

Two loopable 4K test clips live in `assets/`. Noise is nearly incompressible, so the encoder has
to spread its bitrate thin across the whole frame; any region you prioritize (or deprioritize)
becomes clearly visible in the encoded output.

- `roi-test-spinner-4k.mp4` (4 s loop, one full rotation): a sharp checkerboard square labelled
  "ROI" spinning on the spot over a noisy background. Place a region over the spinner and the
  contrast between the clean object (sharp edges, readable text) and the degraded background is
  immediately obvious.
- `roi-test-noise-4k.mp4` (1 s loop): pure full-frame noise, the harshest possible stress test.

1. Add a clip as a Media Source (enable *Loop*) and stretch it to fill the canvas.
2. Open *Tools -> ROI Editor*, drag a region onto the preview (over the spinner) and set its
   priority to 100%.
3. Watch the result in *Tools -> Encoder Output Preview* (or a recording): the region should be
   visibly cleaner than its surroundings. Set priority to -100% to see the inverse.

Note the spinner is baked into the video, so it tests fixed regions; to test item tracking or
pinning, put the spinner clip in its own scaled-down source and move that around.

To try the Image Mask region type, `assets/roi-test-mask-4k.png` is a soft white ellipse on
black: add a Mask region pointing at it and the heatmap shows the priority fading through the
25% buckets. Overwrite the file with any edited version and the ROI re-applies automatically
within about a second.

## Reporting problems

Please open an issue at <https://github.com/krusherdom/obs-roi-ui/issues> (or use the **Report on GitHub** button if the plugin shows an error notice) and include:

1. **Your OBS log** — in OBS: *Help → Log Files → Upload Current Log* (or attach the file from
   `%APPDATA%\obs-studio\logs`). If OBS crashed, also attach the newest file from
   `%APPDATA%\obs-studio\crashes`.
2. **Steps to reproduce** — what you clicked/changed right before the problem.
3. **Your encoder** (NVENC/AMF/QSV/x264 and codec) and OBS version.

## Development notes

This fork was developed with substantial AI assistance (Anthropic's Claude), with human review,
direction, and hands-on testing of every feature. Bug reports are triaged the same way — the
logs above genuinely get read.

Licensed under the GNU GPL v2 (see LICENSE), same as the original.
