# File transfers

## Local layout

`download_session(session_id, destination)` writes:

```text
recordings/
└── 20260716022113/
    ├── session.json        # metadata first (files, size, synced, mode, ...)
    ├── 0001.opus
    ├── 0002.opus
    └── ...
```

## Integrity model

Each file streams to `NNNN.opus.part`. The `.opus` name is published by
atomic rename **only** when the declared file length and the `FILE_END`
CRC32 both match — a partial or corrupted download never leaves a file
that looks complete.

- **BLE**: link-layer reliability plus the final per-file CRC32. A file
  that still fails CRC is a terminal transfer error for the session.
- **UDP**: every datagram is CRC-checked on arrival; the SDK sends
  `FILE_ACK` only after the complete file passes sequence, size, and
  final-CRC validation. A failed file is discarded and NACKed; the
  firmware retransmits just the missing data (or the whole file for the
  legacy 2-byte NACK), and the SDK retries up to the firmware's
  file-level retry budget.

## Resume

For a finished single-file recording, enable byte resume on the first call
and repeat the same call after reconnecting. Use the same destination.

```python
await clip.download_session(sid, "recordings", resume=True)
```

The SDK keeps the contiguous prefix in the existing local `0001.opus.part`
on interruption. It streams the prefix through CRC32, asks the device to
verify it, then receives the remaining bytes and checks the full file. For
a later segment, pass `start_file="0016.opus"` on both calls. UDP gaps and
unverified trailing bytes are excluded. A prefix mismatch or firmware that
rejects byte resume leaves the prefix in place. Omit `resume=True` to
restart from scratch. The default behavior remains unchanged.

For file-level resume, choose the first file to request.

```python
# 1. Explicit resume point (files before it are skipped)
await clip.download_session(sid, "recordings", start_file="0016.opus")

# 2. Ask the device: the session's synced count is the natural resume
details = await clip.session_details(sid)
next_file = f"{details.synced_files + 1:04d}.opus"
```

Files before the selected start file are skipped.

## Progress & cancellation

```python
def on_progress(name: str, done: int, total: int) -> None:
    print(f"{name} {done}/{total} bytes")

result = await clip.download_session(sid, "recordings", progress=on_progress,
                                     timeout=300.0)

# from another task:
await clip.cancel_download()      # AT+CANCEL; by default the current .part is discarded
```

`timeout` is per-file inactivity, not total runtime. A transfer that
exhausts the firmware's retry budget raises `TransferTimeoutError`;
individual firmware command failures raise `CommandError`.

## How a transfer ends

- **BLE**: with the device's `TRANSFER_DONE` frame. A session that is still
  being recorded grows while it is read, so a file count proves nothing here.
- **UDP**: with `TRANSFER_DONE` too — but that frame is one datagram the
  firmware never repeats. When it is lost, the transfer still ends: as soon
  as every file the session lists (from `start_file` on) has arrived and
  passed its CRC32, the SDK waits 3 s for the frame
  (`clip.transfer.TRANSFER_DONE_GRACE_S`) and then finishes normally, with
  `expected_files` set to the number of files it received. A file that never
  reached the card is not sent, so such a session has no complete count: it
  ends with `TransferTimeoutError` after `timeout`, as before.

**`TRANSFER_DONE` alone is not a complete download.** The frame carries no
status: the device sends the same one after `AT+CANCEL` and after a transfer
that stopped on an error (a file it could not read, a link error), with the
files acknowledged so far as its count. The SDK therefore counts what it
verified itself: when the frame arrives before the last file the session
lists, `download_session()` raises `TransferError` (`ended after 2 of 3
files`) and the files that did arrive stay on the disk. `clip.sync --delete`
and `clip.sync-server --delete` stand on that — a session is removed from the
Clip only after every one of its files was received and CRC-checked, never
after a partial pull. Resume it with another download: the device starts
after the files it has already sent.

## Record-while-transferring

Over Bluetooth, recording and transfer can run concurrently — the device
slices recording segments shorter while a transfer is active so fresh audio
becomes downloadable quickly. The SDK needs nothing special for this;
start a download while recording and new files keep arriving in the
session listing. Over Wi-Fi it is different: a stored recording and a Wi-Fi
session exclude each other (the device refuses `AT+WIFI=on` while recording
and `AT+START` while the Wi-Fi is up), so a UDP download always finds a
finished session; the live stream (`AT+START=rtc`) is what runs beside Wi-Fi.
