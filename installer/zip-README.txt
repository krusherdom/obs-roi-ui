ROI Editor Plus (obs-roi-ui) — Encoder Region of Interest for OBS Studio
=========================================================================

A maintained fork of Dennis Sädtler's obs-roi-ui, updated for OBS Studio
32.2+ and extended with an interactive editor, scene-item tracking, image
masks, hotkeys and an obs-websocket API.

Project page / documentation / downloads:
  https://github.com/omegatron/obs-roi-ui

REQUIREMENTS
------------
- OBS Studio 32.2 or newer, Windows 64-bit
- An encoder with ROI support: NVENC, AMF, QSV, or x264

INSTALL (this zip)
------------------
1. Close OBS Studio.
2. Extract this zip into your OBS Studio installation folder
   (usually C:\Program Files\obs-studio), merging folders when prompted.
   The zip contains:
     obs-plugins\64bit\obs-roi-ui.dll
     data\obs-plugins\obs-roi-ui\locale\en-US.ini
3. Start OBS. The tools appear under the "Tools" menu:
   "ROI Editor" and "Encoder Output Preview".

Prefer a guided setup? Use the installer exe from the releases page
instead — it finds your OBS folder automatically.

UPGRADING FROM THE ORIGINAL PLUGIN (1.1.1 or older)
---------------------------------------------------
The old DLL cannot load on OBS 32.2+ (it links FFmpeg libraries OBS no
longer ships). Extracting this zip replaces it. If OBS still reports a
"plugin load error" for obs-roi-ui.dll at startup, delete the stale file
in obs-plugins\64bit and extract again. Your regions are stored in your
scene collection and carry over automatically.

REPORTING PROBLEMS
------------------
Open an issue at https://github.com/omegatron/obs-roi-ui/issues and include:
1. Your OBS log (OBS: Help -> Log Files -> Upload Current Log), plus the
   newest file from %APPDATA%\obs-studio\crashes if OBS crashed.
2. What you did right before the problem.
3. Your encoder (NVENC/AMF/QSV/x264 and codec) and OBS version.

LICENSE
-------
GNU GPL v2, same as the original. Source code:
  https://github.com/omegatron/obs-roi-ui
