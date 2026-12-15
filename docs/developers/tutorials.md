---
description: "Tutorials and projects built on the reSpeaker Clip: speech-to-text and language-model apps, memory, robots and voice input, from Seeed and from the community."
---

# Tutorials and Showcase

Step-by-step guides that build on the Clip. Most of them are maintained on the
Seeed Wiki, where some come from the community; the two at the top live in
this documentation. All of them are one click from the Clip's
[Getting Started page on the Seeed Wiki](https://wiki.seeedstudio.com/respeaker_clip_getting_started/).

## In this documentation

| Tutorial | What you build |
|----------|----------------|
| [RTC live streaming](rtc-streaming.md) | A Python program that receives live Opus audio over BLE, up to a terminal spectrum |
| [Add a custom AT command](../firmware/extend-at.md) | A new command in the firmware, verified on the device over three transports |

## On the Seeed Wiki

### Build your own transcription and summary app

A complete Python application on the Python SDK: live speech-to-text from the
RTC stream, transcription of recordings, speaker diarization and summaries,
behind a small web interface.

![A browser window with a transcript and a summary of a recording](../assets/dev/tutorial-python-app.webp)

[Build Your Own App for reSpeaker Clip with Live STT, Transcription, Diarization
and Summary Using Python SDK](https://wiki.seeedstudio.com/respeaker_clip_python_usage_stt_llm_transcribe/)
— uses the community repository
[`clip-sdk-python-usage`](https://github.com/KasunThushara/clip-sdk-python-usage).

### Add a memory layer

The same idea with long-term memory: transcripts are embedded and stored, so
later conversations can recall what was said before.

![A summary with a recalled memory from an earlier conversation](../assets/dev/tutorial-memory.webp)

[Build Your Own App for reSpeaker Clip, Adding a Memory Layer Using Python SDK](https://wiki.seeedstudio.com/respeaker_clip_python_usage_stt_llm_transcribe_memory/)
— uses the community repository
[`reSpeaker_Clip_Memory`](https://github.com/KasunThushara/reSpeaker_Clip_Memory).

### Integrate the Clip into an existing service

A pattern for long-running Python services: an adapter that owns the device,
lifecycle binding, API routes, and how to survive a Bluetooth disconnect
without losing a command.

[Integrate reSpeaker Clip into Your Service](https://wiki.seeedstudio.com/respeaker_clip_service_integration/)

### Voice input for an AI agent

A plugin for DeepSeek Harness (DSH) that turns the Clip into a microphone for a
desktop AI agent, with local SenseVoice recognition.

![The DSH plugin settings with the Clip panel](../assets/dev/tutorial-dsh.webp)

[Use reSpeaker Clip for Voice Input in DSH](https://wiki.seeedstudio.com/respeaker_clip_for_agent/)

### More

- [reSpeaker Clip AI Chat System Architecture](https://wiki.seeedstudio.com/respeaker_clip_chat_architecture/)
  — how a chat over your recordings is routed, tooled and remembered.
- [Control reBot Arm using voice with reSpeaker Clip](https://wiki.seeedstudio.com/respeaker_clip_rebot_arm/)
  — voice commands drive a robot arm over BLE RTC.
- [Customization: Add a Custom AT Command](https://wiki.seeedstudio.com/respeaker_clip_customization_at_command/)
  — the Wiki version of the guide in this documentation, with a prompt for an
  AI coding agent.

## Built something with the Clip?

Tell us: open a discussion in the
[repository](https://github.com/Seeed-Studio/reSpeaker_Clip) or on the
[Seeed Forum](https://forum.seeedstudio.com/), and it can be listed here.
