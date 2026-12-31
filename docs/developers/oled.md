---
description: "Show text, progress bars, custom graphics and translated captions on the 88 × 48 Clip display."
---

# Custom OLED content

Use Clip firmware and SDKs with OLED support from the 1.1.0 development
branch. Send plain text for ASCII messages. For Chinese, icons or custom
fonts, render pixels on the phone or computer.

## Choose when to display a message

```text
AT+TEXT=Hello Clip
AT+TEXTFOR=15,Reading a long line|Please wait
AT+TEXTFOR=8:1,REC|Hello Clip
AT+CLEAR
```

Send one command at a time. Default priority is zero. Omit the suffix
for idle-only content. Use `:1` to temporarily replace the recording page.
The full screen belongs to the sender, including the area normally used
for the recording dot. Add a recording indicator to your layout if needed.
The firmware does not translate speech. A host can send updated translations
while recording continues. Updates replace the previous message and reset
its timer. See [display priority and interruptions](../protocol/at-commands.md#attext---temporary-oled-message).

## Send a bitmap with AT commands

A frame has 88 columns and 48 rows. The origin is the top left. Split
the image into six horizontal bands, each eight pixels tall. Send the
bands from top to bottom, numbered 0 to 5. Within each band, one byte
represents a column of eight pixels. The least significant bit lights
the top pixel. For example, `01` lights the top, `80` the bottom and
`FF` all eight. Each command contains **176 hex digits** after the last comma.

This Python example prints six commands for a partially filled progress bar.

```python
frame = bytearray(528)
for x in range(4, 84):
    for y in range(17, 31):
        border = x in (4, 83) or y in (17, 30)
        filled = 7 <= x < 55 and 20 <= y <= 27
        if border or filled:
            frame[(y // 8) * 88 + x] |= 1 << (y % 8)

for page in range(6):
    data = frame[88 * page:88 * (page + 1)]
    print(f"AT+BITMAP=10,{page},{data.hex()}")
```

Here are the six commands. Send **one line per write**, waiting for
`{"ok":true}` before the next line. The frame appears after page 5.
For a high-priority image, change `10,` to `10:1,` on every page.
If a command fails, restart at page 0. Use the binary SDK when a BLE
write cannot hold a complete line.

```text
AT+BITMAP=10,0,00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
AT+BITMAP=10,1,00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
AT+BITMAP=10,2,00000000fe0202f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f202020202020202020202020202020202020202020202020202020202fe00000000
AT+BITMAP=10,3,000000007f40404f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f4f404040404040404040404040404040404040404040404040404040407f00000000
AT+BITMAP=10,4,00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
AT+BITMAP=10,5,00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
```

## Send updates from an SDK

Use one connected client or AT transport. Pass a full 528-byte frame
each time. BLE compares raw, RLE and differential sizes and sends the
smallest option. It retries with a full image if the previous frame has
expired. The [wire format](../protocol/at-commands.md#compact-ble-frames)
also works for custom BLE clients. Wait for each update to finish.

| SDK | Text | Bitmap | Clear |
| --- | --- | --- | --- |
| Python | `await client.show_text("Live", 8, priority=True)` | `await client.show_bitmap(frame, 8, priority=True)` | `await client.clear_display()` |
| Flutter | `await at.showText('Live', seconds: 8, priority: true)` | `await at.showBitmap(frame, seconds: 8, priority: true)` | `await at.clearDisplay()` |
| Android | `at.showText("Live", 8, priority = true)` | `at.showBitmap(frame, 8, priority = true)` | `at.clearDisplay()` |
| iOS | `try await at.showText("Live", seconds: 8, priority: true)` | `try await at.showBitmap(frame, seconds: 8, priority: true)` | `try await at.clearDisplay()` |

Use bytes or bytearray in Python, List&lt;int&gt; in Dart, ByteArray in Kotlin
and Data in Swift. Python uses six AT pages for UDP. The default BLE write
size in Python is 182 bytes. Use `write_size=20` for MTU 23.

## Render Chinese on the host

Install Pillow and choose a font file containing the requested characters.
From the repository root, run the following command to print AT pages.

```sh
python sdk/examples/oled_bitmap.py --text "你好世界" --font /path/to/font.ttf --seconds 8 --priority
```

Add `--address <BLE-address>` to send directly with the Python BLE SDK.
Omit `--priority` to display only while idle.
