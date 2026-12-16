# Audio: synthesis, mixing and WAV files (v0.025.0)

`audio_*` works on **buffers**: fixed-length blocks of 32-bit float samples, mono or stereo, any rate from 8 kHz
to 192 kHz (implemented in `src/audio_lib.c`). Times are seconds, volumes are linear (1.0 = full scale; values
above 1 are fine while mixing and are clipped only when a file is saved). Limits: 48 M samples per buffer
(about 9 minutes of 44.1 kHz stereo), 160 M in total, 256 buffers. Call `audio_free` when you are done with a
buffer. Invalid arguments print `Runtime error: ...` and the call does nothing.

## Buffers
| Call | Notes |
|---|---|
| `audio_new(seconds [, rate = 44100 [, channels = 1]])` | silent buffer |
| `audio_free(buf)`, `audio_copy(buf [, start, dur])` | copy a slice |
| `audio_info(buf)` | `{rate, channels, frames, seconds, peak}` |
| `audio_peak(buf [, start, dur])`, `audio_rms(buf [, start, dur])` | level of a window (`audio_rms` drives lip-sync) |
| `audio_samples(buf, start_frame, count [, channel])` | up to 1,000,000 samples as an array, for analysis |

## Synthesis (added into the buffer)
* `audio_tone(buf, start, dur, freq, volume [, opts])`: `wave` = `"sine"` (default), `"square"`, `"saw"`,
  `"triangle"`; `attack` (default 5 ms) and `release` (30 ms) in seconds; `freq_end` sweeps the pitch
  exponentially; `pan` -1..1.
* `audio_noise(buf, start, dur, volume [, opts])`: `color` = `"white"` (default), `"pink"`, `"brown"`;
  `lowpass`, `lowpass_end` (a sweep), `highpass` in Hz; `attack`, `release`, `pan`; `seed` (the same seed always
  gives the same noise, so renders are reproducible).

## Mixing and shaping
* `audio_mix(dst, src, at [, gain [, pan]])`: sample rates must match (use `audio_resample`); mono and stereo are
  converted automatically; anything outside the destination is clipped off.
* `audio_gain(buf, gain [, start, dur])`, `audio_fade(buf, fade_in, fade_out)`, `audio_normalize(buf [, peak = 0.97])`
  (returns the gain it applied).
* `audio_envelope(buf, [[t, gain], ...])`: a linear gain curve, the tool for ducking music under a voice.
* `audio_lowpass(buf, hz)`, `audio_highpass(buf, hz)` (one-pole), `audio_echo(buf, delay, feedback, mix)`.
* `audio_resample(buf, new_rate)` returns a new buffer (linear interpolation, box-averaged when shrinking).
* Panning is a balance law: centre keeps the full level on both channels, panning only turns the far side down.

## Files
* `audio_load(path)` reads PCM 8/16/24/32-bit and float WAV, mono or stereo, and returns `nil` for anything else
  (including truncated or hostile headers; sizes in the file are never trusted). For MP3, AAC, video soundtracks
  and so on convert first: `exec(["ffmpeg", "-i", "in.mp3", "-ar", "44100", "-ac", "1", "out.wav"])`.
* `audio_save(buf, path [, bits = 16])` writes 16-bit PCM or 32-bit float WAV and returns `true` or `false`.

## Example: a beep, a whoosh and a file
```
let a = audio_new(2.0, 44100, 2)
audio_tone(a, 0.2, 0.4, 880, 0.3, {"pan": -0.5})
audio_noise(a, 1.0, 0.6, 0.3, {"color": "pink", "lowpass": 400, "lowpass_end": 4000, "attack": 0.1, "release": 0.3})
audio_fade(a, 0.01, 0.2)
audio_save(a, "beep.wav")
```

## Text to speech
Kosh does not bundle a speech engine. `examples/stickman/voice.kh` shows the pattern: call whatever is installed
through `exec` (espeak-ng, macOS `say`, Windows System.Speech, `edge-tts`) or a web API through `http_download`
(OpenAI, ElevenLabs), convert the result with ffmpeg and read it with `audio_load`.
