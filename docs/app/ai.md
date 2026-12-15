---
description: "Choose the speech-to-text and language-model services the SenseCraft Voice app uses to transcribe and summarize reSpeaker Clip recordings, and test them."
---

# AI: Transcribe and Summarize

The Clip only records. Transcription and summaries are done by services that
you choose and configure in the app: a **speech-to-text** service turns the
audio into a transcript, and a **language model** turns the transcript into
notes that follow a template.

<div class="shot-row">
  <img src="../assets/app/ai-config.jpg" alt="AI Configuration page with the STT and LLM services and the prompt templates">
  <img src="../assets/app/stt-form.jpg" alt="Form for a speech-to-text provider">
  <img src="../assets/app/llm-form.jpg" alt="Form for a language model provider">
</div>

## Set up the services

Open the **AI CONFIG** tab at the bottom of the app. Two entries matter:

- **STT Service** — the speech-to-text service. *Not configured* means nothing
  has been set up yet.
- **LLM Service** — the language model for summaries.

### Speech-to-text

Tap the configuration entry next to **STT Service**, choose a provider and fill
in what it needs:

| Provider | What to enter |
|----------|---------------|
| OpenAI Whisper | Base URL and API key (both optional — the defaults work) |
| Google Gemini | API key |
| Deepgram | API key |
| Aliyun | API key, or App Key with Access Key ID and Access Key Secret |
| Self-hosted FunASR | Base URL of your own server; API key optional |
| Local Whisper | Base URL of a Whisper server you run; key optional |
| Vosk | Base URL of a Vosk server |
| Baidu | APP ID, API key and secret key |
| Tencent Cloud | Secret ID and secret key |
| Doubao | App ID, cluster and access token |
| iFlytek | Transcription mode and App ID, plus the key that mode needs |
| On-device local STT | The path of a model on the phone |

"Local" and "self-hosted" let you keep the audio on your own machines.

### Language model

Tap **LLM Service**, then **Add New Configuration** or the plus button:

<figure>
  <img src="../assets/app/llm-add.jpg" alt="LLM Providers page, empty, with the Add New Configuration button">
  <figcaption>No language model is configured until one is added here.</figcaption>
</figure>

| Field | Meaning |
|-------|---------|
| Provider | OpenAI GPT, Anthropic Claude, Google Gemini, Llama, Doubao, Qwen, DeepSeek, OpenRouter |
| Name | A name of your choice, shown in lists |
| API key | The provider's key (not needed for Llama) |
| Base URL | Needed when the provider has no default address |
| Model | The model to use, for example `gpt-4o` or `deepseek-chat` |

### Test and save

Fill in the fields, tap **Test Connection**, and save once the test passes.
The test runs the service with your settings, so a wrong key or address shows
up immediately.

The per-vendor field names and defaults are also listed in the app
repository, in
[`ai_provider_params.md`](https://github.com/Seeed-Studio/reSpeaker_Clip/blob/main/mobile/app/docs/ai_provider_params.md).

## Templates

A template decides the structure of the summary. The app ships with **Meeting
Summary**, **Class Summary**, **Lecture Summary**, **Daily Dialogue** and
**Daily Conversation Summary**. Under **AI CONFIG** you can add templates of
your own and edit them, share one with other people by a key, or import one
with a key.

## Transcribe a recording

1. Open a recording. Without a transcript, the page offers
   **Transcribe & Summarize**.
2. In the sheet, choose:
   - the **template**,
   - **Auto Speaker Labeling**, to mark who spoke in the transcript,
   - the **audio language** — automatic, Chinese or English,
   - the **STT model** and the **LLM model** to use.
3. Tap **Generate Now**.

<div class="shot-row">
  <img src="../assets/app/transcribe.jpg" alt="A recording without a transcript, with the Transcribe & Summarize button">
  <img src="../assets/app/summary.jpg" alt="Transcribe and summarize: template, speaker labelling, audio language, models">
</div>

Transcription and summary can also be run one without the other
(**Transcribe**, **Summarize**) on the recording's page, and for many
recordings at once with **Batch transcribe** or **Generate AI Summary** in the
file list.

Every summary is kept: the recording's **Session History** lists the versions,
so you can go back to an earlier one.

## Your data

- **Nothing is sent without your OK.** The first time audio or text would leave
  the phone, the app shows the **AI data sharing** dialog and waits for
  **Allow and continue**.
- **The services are yours.** Audio goes to the speech-to-text provider you
  configured, and the transcript to the language model provider — with their
  keys. With a self-hosted or on-device provider, the data stays with you.
- **The keys are stored with your account.** A provider configured on one
  phone is available on every phone you sign in with.
- **The Clip is not involved.** It has no connection to these services; it only
  records.
