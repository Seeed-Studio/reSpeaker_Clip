---
description: "Stream live audio from a reSpeaker Clip while it records: the RTC stream over BLE or Wi-Fi UDP, its frames, the Python receivers and an example."
---

# RTC Live Streaming

A normal recording goes to the storage and is downloaded afterwards. **RTC
live streaming** skips the storage: the encoded audio is sent to your program
while it is recorded — about one Opus packet every 20 milliseconds.

<figure>
  <img src="../assets/diagrams/rtc-lifecycle.svg" alt="Sequence: start_rtc sends AT+START=rtc, stream_rtc sends AT+DOWNLOAD, the device sends STREAM_START and STREAM_DATA frames, stop_recording ends with STREAM_END">
  <figcaption>The stream is established in two steps, then flows until it is stopped.</figcaption>
</figure>

> RTC here means *reSpeaker Clip streaming*, not WebRTC. There is no browser,
> no SDP and no ICE — a Clip producing Opus frames and a Python program
> consuming them over BLE or Wi-Fi UDP.

## What you need

- A Clip with firmware **0.1.5 or later** for BLE streaming, or **1.0.0 or
  later** for Wi-Fi UDP streaming (`AT+VERSION` to check;
  `clip.firmware_version()` in the SDK).
- Python 3.10 or newer, and either a Bluetooth LE adapter or a Wi-Fi
  connection to the Clip (access point or router mode).
- The [Python SDK](python-sdk.md) with its examples:

```sh
cd sdk
python -m pip install -e '.[ble,examples]'
```

RTC streaming runs over **BLE** (File Data characteristic) **or Wi-Fi UDP**
(port `8089`, same `STREAM_START`/`STREAM_DATA`/`STREAM_END` binary frames).
When Wi-Fi is up, the firmware automatically runs RTC in **normal
(non-enhanced) Opus mode** — bypassing SpeexDSP noise suppression so the
encoder and Wi-Fi stack share the system heap comfortably — without changing
your saved `AT+MODE` setting. On BLE with Wi-Fi off, your configured mode
(`normal` or `enhanced`) applies as usual.

## Try it first

The SDK ships a terminal spectrum that reacts to your voice as you speak:

```sh
python examples/demo_stream_fft_display.py            # scans for "Clip", streams until Ctrl-C
python examples/demo_stream_fft_display.py --address AA:BB:CC:DD:EE:FF --duration 30
```

![A terminal showing a live audio spectrum drawn with block characters](../assets/dev/rtc-fft.gif)

If you only want proof that the firmware streams, `clip.stream` captures the
packets to a log file and prints the statistics:

```sh
clip.stream --transport ble --duration 10
clip.stream --transport udp --host 192.168.199.242 --duration 10   # router (STA) or AP (192.168.4.1)
```

## The minimal program

```python
import asyncio

from clip import BleTransport, ClipClient
from clip.stream import StreamReceiver


def on_frame(opus_packet: bytes) -> None:
    print(len(opus_packet))       # one Opus packet, about 20 ms of audio


async def main() -> None:
    transport = BleTransport(name="Clip")
    async with ClipClient(transport) as clip:
        receiver = StreamReceiver(on_frame=on_frame)

        session = await clip.start_rtc()               # AT+START=rtc
        token = await clip.stream_rtc(session, receiver)   # AT+DOWNLOAD=<session>
        try:
            await receiver.wait_start(timeout=10)      # STREAM_START has arrived
            await asyncio.sleep(10)                    # consume the live stream
            await clip.stop_recording()                # AT+STOP ends the stream
            await receiver.wait_end(timeout=5)         # STREAM_END
        finally:
            # always release the handler slot, even on an error path
            transport.detach_file_frame_handler(token)

        print(receiver.frames_received, "frames")

asyncio.run(main())
```

The two calls are best told apart like this:

- `start_rtc()` — *start producing audio*. The microphones run, nothing is
  sent yet. The device returns a session id.
- `stream_rtc(session, receiver)` — *start receiving audio*. It sends
  `AT+DOWNLOAD` for that session and attaches your receiver. Audio that was
  queued before this call is discarded on purpose: RTC delivers *now*.

Keep the callback light. It runs on the receive path, so hand the bytes to a
queue or another thread and do the heavy work elsewhere.

## What arrives

Each callback delivers plain `bytes`: one Opus-encoded packet, not WAV, not
PCM — the SDK has already parsed the stream frames. The audio is mono, 16 kHz,
about 20 ms per packet.

Because the payload is compressed, decode it before treating it as samples:

```python
import opuslib

decoder = opuslib.Decoder(16000, 1)          # 16 kHz, mono
pcm = decoder.decode(opus_packet, 320)       # 320 samples = 20 ms
```

The receiver keeps live statistics — `frames_received`, `bytes_received`,
`sequence_gaps`, `avg_inter_frame_ms`, `max_inter_frame_ms`,
`first_frame_delay_s`, and `end_reason` after the stream ends. A non-zero
`sequence_gaps` is a protocol anomaly rather than a lost-frame count: the
device advances the sequence number only after a frame was handed to the
link, and drops frames under backpressure instead of blocking.

One receiver can feed more than one consumer: `receiver.add_sink(sink)` adds a
tap that sees the same packets. The SDK brings two: `StreamCapture`, which
writes the packets to a length-prefixed `.bin` log (it is what `clip.stream`
uses), and `StreamConsumer`, which pushes bounded chunks to an async callback
for forwarding or streaming recognition.

## Why the demo has a jitter buffer

BLE deliveries do not arrive evenly — `20, 20, 35, 5, 20 ms` is a normal
sequence of gaps. `clip.jitter.JitterBuffer` smooths it into a steady rhythm:
the demo fills the buffer with `put()` from the frame callback and takes one
frame every 20 ms with `get()` from a processing thread. `get()` returns
`None` on an underrun, and when the consumer falls behind the buffer drops the
oldest frames to catch up with the live edge. The default depth is five
frames, 100 ms.

<figure>
  <img src="../assets/diagrams/audio-pipeline.svg" alt="Audio pipeline from the microphones through merge, high-pass, AGC, limiter and Opus to the live stream">
  <figcaption>The stream leaves the pipeline at the Opus encoder; nothing is written to the storage.</figcaption>
</figure>

## Rules of the stream

- **It is a session.** `start_rtc()` has to be followed by `stream_rtc()` on
  the **same transport** (BLE or UDP); a session that nobody subscribes to is
  aborted five seconds after it started.
- **It shares the channel with downloads.** A file transfer and an RTC stream
  both use the file-data path, so they are mutually exclusive — `AT+DOWNLOAD`
  for a file is refused while the stream runs, and vice versa.
- **It works beside Wi-Fi in non-enhanced mode.** While Wi-Fi (AP or router)
  is active, stored SD recordings are refused, but `AT+START=rtc` succeeds
  over UDP or BLE (with SpeexDSP bypassed). `AT+STOP` returns the device to
  `WIFI_SYNC`; closing Wi-Fi while a UDP RTC stream runs stops the stream and
  returns to `IDLE`.
- **It ends with a normal stop.** `AT+STOP` (or `clip.stop_recording()`), a
  transport disconnect, or the 5-second timeout ends the stream with
  `STREAM_END`.
- **AT+PAUSE and AT+RESUME work**, and pause discards queued frames.
- **The button does not start it.** A button recording always goes to the
  storage — a gesture that silently skips it would be too easy to trigger.

## What to build next

The SDK hands you live, decode-ready audio; everything after that is yours:

- a live spectrum, like the demo;
- voice-activity detection or a wake word;
- streaming speech recognition;
- a relay to a WebSocket or a voice assistant.

For device control and downloads, see the [Python SDK](python-sdk.md); the
frame formats are in [BLE File Transfer](../protocol/ble-file-transfer.md).
