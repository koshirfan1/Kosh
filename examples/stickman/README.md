# Stickman Studio — Kosh edition (phase 4: the AI director)

Give it a topic, get a narrated stickman film. Everything is **pure Kosh**: the director that talks to a language
model, the skeleton and motion, themed scenes drawn with the native anti-aliased `canvas_*` library, a narrator
with lip-sync, sound effects and music synthesised with `audio_*`, and ffmpeg (through `exec()`) to encode and
mux. Needs Kosh v0.025.0+ and `ffmpeg` on PATH; a TrueType font for captions (searched in `scene.kh`); optionally a
voice engine and a language model (both fall back gracefully, see below).

    kosh main.kh make "How do rainbows form?"         # the director writes the film, then it is rendered
    kosh main.kh director "How do rainbows form?"     # only write out/project.json: edit it, then render it
    kosh main.kh render out/project.json              # render a project (no file = the built-in demo)
    kosh main.kh audio  out/project.json              # only build out/audio.wav (try a voice or the mix quickly)
    kosh main.kh preview 12.5 out/project.json        # one frame at t = 12.5 s -> out/preview.png

`make` / `director` options: `--seconds 60`, `--lang English`, `--tone "friendly and clear"`, `--llm anthropic:model`,
`--attempts 3`, `--offline` (skip the model), `--strict` (fail instead of falling back to the template).

## The language model (`llm.kh`, `director.kh`)
Set `STICKMAN_LLM` to `provider` or `provider:model` (without it the first provider with a key in the environment is used):

| Setting | Needs |
|---|---|
| `anthropic[:model]` | `ANTHROPIC_API_KEY` (`ANTHROPIC_BASE_URL` optional) |
| `openai[:model]` | `OPENAI_API_KEY` (`OPENAI_BASE_URL` optional) |
| `groq[:model]` | `GROQ_API_KEY` |
| `ollama[:model]` | nothing; `OLLAMA_BASE_URL`, default `http://localhost:11434` |
| `compat:model` | `LLM_BASE_URL` (+ `LLM_API_KEY`) for any server that speaks the OpenAI chat API (LM Studio, vLLM, ...) |

`STICKMAN_LLM_MODEL` sets the model when the setting does not name one; `STICKMAN_LLM_TEMPERATURE` sets it or
turns it off (`off`). **The built-in default model names are placeholders** (providers rename and retire models):
name the model you actually have. API keys come from the environment, travel only in a request header and are never
printed or included in an error message.

How a film is made: the model gets a system prompt generated from the project schema (acts, themes, props, limits,
a word budget for the target length) and the topic wrapped in markers with the note that it is subject matter, not an
instruction. Its reply is **untrusted**: the JSON is extracted (fences and chatter are fine) and run through
`project_check()`. A rejected reply is sent back with the exact problems and the model gets up to `--attempts`
tries; things that can be repaired safely (an unknown theme, a quoted number, an over-long sentence, a prop that does
not exist) are repaired and reported as notes. If there is no model, it is unreachable, or every attempt fails, a plain
template script about the topic is used (unless `--strict`), so `make` always produces a film.

## The project file (`project.kh`)
Plain JSON that you can write or edit yourself:

    {"title": "How rainbows form",
     "scenes": [
       {"theme": "day",                                  # day | sunset | night | snow
        "props": [{"type": "tree", "x": 1000, "scale": 1.2}],    # tree | pine | house | rock | bush | flower
        "start_x": 150,                                  # where the figure stands when the scene opens
        "steps": [
          {"act": "walk", "to": 560, "say": "Hello!"},   # idle | walk | run | wave | talk | jump
          {"act": "wave", "dur": 1.5, "say": "Welcome."}]}]}

`say` is spoken and shown as the caption (the step grows to fit the speech); `caption` is on-screen text without
narration. Limits enforced for every project, whoever wrote it: 12 scenes, 80 steps, 8 props per scene, 220
characters per sentence, 6000 spoken characters in all, positions inside the frame, 1 MB per file.
Scenes fade through black into each other; the title shows for the first 3 s.

## Voices (`voice.kh`) and sound (`sound.kh`)
Set `STICKMAN_VOICE` to `espeak:en-us`, `say:Samantha`, `sapi`, `edge:en-US-AriaNeural`, `openai:alloy`,
`elevenlabs:<voice_id>` or `off`; without it the first working engine is used. Sentences are cached in
`out/voice_cache/`. The mouth follows the voice level, footsteps land on the gait's foot strikes, the jump has a
whoosh and a thud, and a generated music bed ducks under the voice.

## Files
| File | What it does |
|---|---|
| `main.kh` | the command line: make / director / render / audio / preview |
| `director.kh`, `llm.kh` | prompt, provider requests and parsing, retry with feedback, offline template |
| `project.kh` | the project format, `project_check()` (the only door for untrusted text), the demo |
| `rig.kh`, `motion.kh` | skeleton, actions, timeline (scenes, narration, footstep times) |
| `scene.kh`, `render.kh` | themes (day / sunset / night with moon and stars / snow), props, clouds, captions, frame assembly |
| `voice.kh`, `sound.kh`, `video.kh` | speech engines + cache, effects + music + mix, ffmpeg segments / concat / mux |

## What was and was not tested
Run here: the whole pipeline (director -> project -> espeak narration -> video), against a mock server that
imitated the Anthropic and OpenAI-style APIs, including a first reply that was invalid and had to be retried, a
rejected key, and an unreachable server; request shapes, headers and bodies for every provider and every response
shape are unit-tested. **No real model was called** (no keys, no internet), so prompt quality with a real model is
unproven. Expect to tune `director_system_prompt()` and to try `--attempts 4` with a smaller local model.

## Known limits
* Urdu/Arabic needs a text-shaping step in the canvas (letters are drawn in isolated forms) and a voice that speaks
  it: phase 6. Word-level caption timing needs speech recognition: phase 6.
* The default `espeak` voice is robotic; use one of the other engines for a natural voice.
* Props, themes and acts are a fixed vocabulary; the model cannot invent new scenery.
