# Stickman Studio — Kosh edition (phase 1)

A stickman animation engine written in **pure Kosh**. It renders frames with the
`vision_*` natives and encodes the video by calling ffmpeg through the new `exec()`
builtin. Needs Kosh v0.023.0 or newer (for `exec()`) and `ffmpeg` on PATH.

    kosh main.kh                 # renders out/demo.mp4  (~55 s, 385 frames)
    kosh main.kh preview 3.5     # one frame at t = 3.5 s -> out/preview.png

| File | What it does |
|---|---|
| `rig.kh` | skeleton + forward kinematics; the pelvis height is solved from the legs so feet stay on the ground |
| `motion.kh` | actions (idle, walk, run, wave, talk, jump), cross-fades between them, timeline builder |
| `scene.kh` | sky, sun, clouds, hills, ground, shadow, captions |
| `render.kh` | draws the figure (round-capped strokes, far limbs shaded for depth) |
| `video.kh` | PNG frames -> H.264 MP4, lanczos downscale 1920x1080 -> 1280x720 (poor man's anti-aliasing) |
| `main.kh` | the demo script: edit the `timeline_build([...])` list to make your own scene |

## Timeline

    {"act": "walk", "to": 760, "caption": "Hi!"}     # duration from distance / speed
    {"act": "wave", "dur": 2.2}
    {"act": "jump", "dur": 1.2, "dx": -150}
    {"act": "run",  "to": 1560}
    {"act": "talk", "dur": 2.4}   {"act": "idle", "dur": 1.0}

## Known limits (next phases)
* Captions use the built-in 5x7 bitmap font: ASCII only. Urdu needs TTF + shaping (phase 6).
* No alpha blending, gradients or sprite compositing in `vision_*` yet (phase 2: native canvas).
* No audio / voice-over yet (phase 3: TTS via `http_download` + ffmpeg mux).
