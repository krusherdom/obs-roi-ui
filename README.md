# OBS ROI / Encoder Output Preview
#### A plugin for encoding nerds.

This plugin adds two new features to OBS, accessible via the "Tools" menu:
1. Region of Interest Editor
2. Encoder Output Preview

## Region of Interest Editor

![screenshot](repo/screenshot.png)

The ROI editor makes it possible to specify regions for the encoder to (de-)prioritise.

### Features

- Per-Scene configuration
- Scene Item Region
    + Follows a scene item
- Manual Region
    + Manual size and position
- "Center Focus" region
    + Adds rectangular or radial ROI to center of screen, ideal for first-person games

### Encoder Support

- NVIDIA NVENC
- AMD AMF
- Intel QSV
- x264

## Encoder Output Preview

![screenshot](repo/screenshot_preview.png)

The Encoder Output Preview makes it easily possible to check encoder settings without having to start a stream or recording.  
This makes it the ideal companion to the ROI Editor, as the effect of changes on the encoded output can be observed in near real-time.

### Features

- Preview recording and streaming encoders, regardless of whether the outputs are active
- Preview Source can be added to scenes, allowing it to be accessible via multiview and OBS projectors
- Compatible with H.264, AV1, and HEVC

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
