# Stickman Studio — Kosh edition (phase 2)

A stickman animation engine written in **pure Kosh**. Frames are drawn with the native anti-aliased `canvas_*`
library (v0.024.0+) and encoded by calling ffmpeg through the `exec()` builtin. Needs `ffmpeg` on PATH and a
TrueType font for captions (searched in `scene.kh`; without one the video is made without text).

    kosh main.kh                 # renders out/demo.mp4  (~15 s for the 16 s demo, 383 frames)
    kosh main.kh preview 3.5     # one frame at t = 3.5 s -> out/preview.png

| File | What it does |
|---|---|
| `rig.kh` | skeleton + forward kinematics; the pelvis height is solved from the legs so feet stay on the ground |
| `motion.kh` | actions (idle, walk, run, wave, talk, jump), cross-fades between them, timeline builder |
| `scene.kh` | sky with sun glow, blurred hills, clouds, ground, soft shadow, caption box, title, font lookup |
| `render.kh` | draws the figure, builds the static layers once (`render_setup`), assembles each frame |
| `video.kh` | BMP frames -> H.264 segments -> concat; keeps temporary disk use small |
| `main.kh` | the demo script: edit the `timeline_build([...])` list to make your own scene |

## Timeline

    {"act": "walk", "to": 520, "caption": "Hi!"}     # duration from distance / speed
    {"act": "wave", "dur": 2.2}
    {"act": "jump", "dur": 1.2, "dx": -100}
    {"act": "run",  "to": 1040}
    {"act": "talk", "dur": 2.4}   {"act": "idle", "dur": 1.0}

## Known limits (next phases)
* Urdu/Arabic captions need a text-shaping step (the canvas draws letters in isolated forms): phase 6.
* No audio / voice-over yet: phase 3 (TTS through `http_download`, ffmpeg mux).
