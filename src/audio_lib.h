#ifndef KOSH_AUDIO_LIB_H
#define KOSH_AUDIO_LIB_H
/*
 * audio_lib — float audio buffers, synthesis, mixing, effects and WAV I/O.
 *
 * A buffer is a fixed-length block of 32-bit float samples (mono or stereo, any rate from 8 kHz to
 * 192 kHz). Times are in seconds, volumes are linear (1.0 = full scale, may exceed 1 while mixing).
 *
 *   audio_new(seconds [, rate = 44100 [, channels = 1]])   audio_free(buf)   audio_copy(buf [, start, dur])
 *   audio_info(buf) -> {rate, channels, frames, seconds, peak}
 *   audio_peak(buf [, start, dur])   audio_rms(buf [, start, dur])   audio_samples(buf, start_frame, count [, channel])
 * Synthesis (added into the buffer)
 *   audio_tone(buf, start, dur, freq, volume [, {wave, attack, release, freq_end, pan}])
 *        wave: "sine" (default) | "square" | "saw" | "triangle"; freq_end sweeps exponentially
 *   audio_noise(buf, start, dur, volume [, {color, lowpass, lowpass_end, highpass, attack, release, pan, seed}])
 *        color: "white" (default) | "pink" | "brown"
 * Mixing and shaping
 *   audio_mix(dst, src, at [, gain [, pan]])    same rate required; mono/stereo converted
 *   audio_gain(buf, gain [, start, dur])   audio_fade(buf, fade_in, fade_out)
 *   audio_envelope(buf, [[t, gain], ...])  linear gain curve (ducking, swells)
 *   audio_normalize(buf [, peak = 0.97]) -> gain applied
 *   audio_lowpass(buf, hz)  audio_highpass(buf, hz)  audio_echo(buf, delay, feedback, mix)
 *   audio_resample(buf, new_rate) -> new buffer
 * Files
 *   audio_load(path) -> buffer or nil     PCM 8/16/24/32-bit and float WAV, mono or stereo
 *   audio_save(buf, path [, bits = 16])   -> bool   bits: 16 (PCM) or 32 (float)
 */
#include "interpreter.h"
#include "vm.h"

void audio_register_all_vm(VM *vm);

#endif
