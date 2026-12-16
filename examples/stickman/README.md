# Stickman Studio — Kosh edition (phase 3)

A stickman animation engine written in **pure Kosh**: skeleton and motion, a scene drawn with the native
anti-aliased `canvas_*` library, a narrator with lip-sync, sound effects and music synthesised with `audio_*`,
and ffmpeg (through `exec()`) to encode and mux. Needs Kosh v0.025.0+, `ffmpeg` on PATH, a TrueType font
for captions (searched in `scene.kh`) and, for narration, any of the voice engines below.

    kosh main.kh                 # renders out/demo.mp4 with sound (about 20 s for the 23 s demo)
    kosh main.kh audio           # only builds out/audio.wav: the fast way to try a voice or the mix
    kosh main.kh preview 3.5     # one frame at t = 3.5 s -> out/preview.png

## Voices (`voice.kh`)
Set `STICKMAN_VOICE` to `provider` or `provider:voice`; without it the first working engine is used.

| Setting | Engine |
|---|---|
| `espeak:en-us` | offline, free (espeak-ng) |
| `say:Samantha` | macOS built-in |
| `sapi:Microsoft Zira Desktop` | Windows built-in (System.Speech) |
| `edge:en-US-AriaNeural` | `pip install edge-tts` (internet) |
| `openai:alloy` | needs `OPENAI_API_KEY` (`OPENAI_TTS_MODEL` optional) |
| `elevenlabs:<voice_id>` | needs `ELEVENLABS_API_KEY` (`ELEVENLABS_MODEL` optional) |
| `off` | no narration; captions are timed from the word count |

Every sentence is converted to a 44.1 kHz mono WAV and cached in `out/voice_cache/` under a hash of engine, voice,
speed and text, so re-rendering is free and paid engines are called once per sentence. The `espeak`, OpenAI and
ElevenLabs paths were run here (the web engines against a mock server that checked method, headers and JSON
body); `say`, `sapi` and `edge` follow the same pattern but were not run, and no live API was called.

## How it fits together
| File | What it does |
|---|---|
| `rig.kh` | skeleton + forward kinematics; the pelvis height is solved from the legs so feet stay on the ground |
| `motion.kh` | actions, cross-fades, timeline builder (narration lengthens a segment), footstep times from the gait |
| `voice.kh` | engines, ffmpeg conversion, cache, `voice_prepare()` attaches a clip and its length to each `say` segment |
| `sound.kh` | footsteps, jump whoosh, landing thud, chime, a generated Am-F-C-G music bed that ducks under the voice, and `sound_soundtrack()` which mixes it all |
| `scene.kh`, `render.kh` | sky, hills, clouds, shadow, word-wrapped captions, the figure; the mouth opens with the narration level |
| `video.kh` | BMP frames -> H.264 segments -> concat -> mux with the audio |
| `main.kh` | the demo script: edit the `script` list |

## Script format
    {"act": "walk", "to": 520, "say": "Hi!"}          # "say" is spoken AND shown as the caption
    {"act": "wave", "dur": 1.0, "say": "Hello"}       # the segment grows to fit the speech
    {"act": "run",  "to": 1040, "caption": "Running..."}   # a caption without narration
    {"act": "jump", "dur": 1.2, "dx": -100}           # whoosh at take-off, thud on landing
    {"act": "talk", "dur": 2.4}   {"act": "idle", "dur": 1.0}

## Known limits
* Urdu/Arabic needs a text-shaping step in the canvas (letters are drawn in isolated forms), and a voice that speaks
  Urdu: phase 6.
* Word-level caption timing (highlighting the word being spoken) needs speech recognition: phase 6.
* The default `espeak` voice is robotic; use one of the other engines for a natural voice.
