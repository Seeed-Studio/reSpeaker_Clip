# Audio and DSP

Audio is implemented in `applications/clip/src/audio.c`; inspect its current
Kconfig use before changing quality, latency, or CPU assumptions.

## Modes

| Mode | Channels | Processing | Opus rate |
|---|---:|---|---|
| `normal` | 1 | The two microphones delay-aligned and merged; high-pass, integer AGC, limiter; SpeexDSP off | 32 kbps |
| `enhanced` | 1 | The same merge, then SpeexDSP noise suppression and dereverberation | 32 kbps |

Both modes are mono and use the same bitrate and complexity constants
(`CONFIG_CLIP_ENHANCED_BITRATE`); `CONFIG_CLIP_NORMAL_BITRATE` and
`CONFIG_CLIP_NORMAL_COMPLEXITY` are unused. Mode is selected by `AT+MODE`, or
for the recordings that follow by `AT+START=<mode>` without changing the
stored setting. There is no supported runtime AT control for individual DSP
parameters. Keep audio tuning in firmware config and validate recordings
rather than adding stale command wrappers.

## Memory

The Opus encoder (about 15 KB) and, in enhanced mode, the SpeexDSP
preprocessor (about 36 KB more) are taken from the 70.9 KB system heap when a
recording starts and released when it stops — also when a start fails after
the codec was created (`release_codec_state()`). A Wi-Fi session holds 22–36 KB
of the same heap, which is why recording and Wi-Fi exclude each other and why
the state must never stay cached between recordings (docs/firmware/architecture/threads-and-memory.md has
the measured table).

## Segmentation and transfer

Audio encodes 20 ms frames and writes length-prefixed raw Opus packets to each
chunk. Segments are shorter while a transfer is active
(`CONFIG_CLIP_AUDIO_SEGMENT_DURATION_SYNC`) and longer otherwise
(`CONFIG_CLIP_AUDIO_SEGMENT_DURATION_NO_SYNC`). A pause/resume creates a new
chunk in the same session; nothing is encoded while paused.

`dmic_read()` timeouts have recovery logic. Treat new timeout warnings as a
timing/storage/interrupt regression until measured; do not mask them with a
blind retry.
