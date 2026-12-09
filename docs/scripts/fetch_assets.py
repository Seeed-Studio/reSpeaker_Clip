#!/usr/bin/env python3
"""Fetch and optimise the images used by the documentation.

    pip install pillow
    python3 docs/scripts/fetch_assets.py [name ...]

Every source is Seeed's own product material: the reSpeaker Clip gallery on
media-cdn.seeedstudio.com and the reSpeaker Clip pages of the Seeed Wiki on
files.seeedstudio.com. The originals are large (up to 8000 px wide); this
script downloads them, shrinks and re-encodes them for the web, and writes the
results under docs/assets/ and docs/public/images/, overwriting what is there.
With one or more names only those files are produced.

Provenance is recorded here so an image can be refreshed when the product
photos or the app screenshots change.
"""
import io
import os
import sys
import urllib.request
from concurrent.futures import ThreadPoolExecutor

from PIL import Image

DOCS = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
WIKI = "https://files.seeedstudio.com/wiki/reSpeaker_Clip/"
STORE = "https://media-cdn.seeedstudio.com/media/catalog/product/cache/bb49d3ec4ee05b6f018e93f896b8a25d/"
HEADERS = {
    # The CDNs answer 403 to bare clients; these are the headers a browser sends.
    "User-Agent": "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0 Safari/537.36",
    "Accept": "image/avif,image/webp,image/apng,image/*,*/*;q=0.8",
    "Referer": "https://wiki.seeedstudio.com/",
}

# name -> (source URL, output format, max width, extra options)
ASSETS = {
    # --- site-only (home page hero and favicon) -----------------------------
    # Transparent renders with a lot of empty margin: trimmed to their content.
    "public/images/hero.webp": (WIKI + "respeaker_clip_render_02.png", "webp", 640, {"quality": 86, "trim": True}),
    "public/images/favicon.png": (STORE + "3/_/3_28_3.jpg", "icon", 128, {}),
    # --- product ------------------------------------------------------------
    "assets/product/intro.webp": (STORE + "c/h/chatgpt_image_2026_7_1_14_09_25.png", "webp", 1400, {"quality": 82}),
    "assets/product/front.webp": (STORE + "3/_/3_28_3.jpg", "webp", 1050, {"quality": 84}),
    "assets/product/back.webp": (STORE + "4/_/4_20_3.jpg", "webp", 1100, {"quality": 84}),
    "assets/product/pair.webp": (STORE + "2/_/2_10_34.png", "webp", 900, {"quality": 84, "trim": True}),
    "assets/product/banner.webp": (WIKI + "clip-banner.jpg", "webp", 1600, {"quality": 80}),
    "assets/product/hardware.jpg": (WIKI + "respeaker_clip_hardware_cropped.jpg", "copy", 0, {}),
    "assets/product/wearing.jpg": (WIKI + "respeaker_clip_wearing_methods.jpg", "copy", 0, {}),
    "assets/product/recording-ops.webp": (WIKI + "respeaker_clip_recording_operation.png", "webp", 0, {"lossless": True}),
    "assets/product/app-qr.png": (WIKI + "respeaker_clip_app_download_qr.png", "copy", 0, {}),
    "assets/product/card-getting-started.webp": (WIKI + "clip-style/respeaker_clip_nav_getting_started.png", "webp", 800, {"quality": 80}),
    "assets/product/card-basic-sdk.webp": (WIKI + "clip-style/respeaker_clip_nav_basic_sdk.png", "webp", 800, {"quality": 80}),
    "assets/product/card-service.webp": (WIKI + "clip-style/respeaker_clip_nav_service_integration.png", "webp", 800, {"quality": 80}),
    "assets/product/card-firmware.webp": (WIKI + "clip-style/respeaker_clip_nav_firmware_sdk.png", "webp", 800, {"quality": 80}),
}

# SenseCraft Voice app screenshots (wiki, 1080 x 2340 each).
APP_SHOTS = {
    "add-device": "respeaker_clip_app_add_device.jpg",
    "scan": "respeaker_clip_app_scan_device.jpg",
    "pair": "respeaker_clip_app_pair_device.jpg",
    "ai-config": "respeaker_clip_app_ai_config_stt.jpg",
    "stt-form": "respeaker_clip_app_stt_provider_form.png",
    "llm-add": "respeaker_clip_app_llm_provider_add.jpg",
    "llm-form": "respeaker_clip_app_llm_provider_form.png",
    "transcribe": "respeaker_clip_app_transcribe_entry.png",
    "summary": "respeaker_clip_app_transcribe_summary_options.png",
    "ota-dfu": "respeaker_clip_ble_ota_dfu_button.png",
    "ota-mode": "respeaker_clip_ble_ota_mode.png",
    "demo-scan": "clip-flutter/image_2.jpg",
    "demo-log": "clip-flutter/image_1.jpg",
}
for _name, _file in APP_SHOTS.items():
    ASSETS[f"assets/app/{_name}.jpg"] = (WIKI + _file, "jpeg", 540, {"quality": 82})

# Terminal screenshots of the command-line tools (wiki "Basic SDK" page). They
# are text on two flat colours: a 64-colour palette PNG is a quarter of the
# size of the true-colour original and still crisp.
for _name in ("status.jpg", "recording.jpg", "sync.jpg", "delete.jpg", "list.png", "get_set.png",
              "terminal.png", "wifi-on.png", "wifi-status.png", "wifi-off.png", "udp_sync.png",
              "sync_tools.png", "ble_terminal.png"):
    ASSETS[f"assets/dev/cli-{_name[:-4].replace('_', '-')}.png"] = (WIKI + "sdk/" + _name, "png-pal", 1400, {})
ASSETS["assets/dev/rtc-fft.gif"] = (WIKI + "rtc/rtc_fft_terminal.gif", "copy", 0, {})

# Tutorial illustrations.
ASSETS["assets/dev/tutorial-python-app.webp"] = (WIKI + "app_python/clip-python-app-3.jpg", "webp", 1200, {"quality": 78})
ASSETS["assets/dev/tutorial-memory.webp"] = (WIKI + "app_python/clip_memory_demo.png", "webp", 1200, {"quality": 78})
ASSETS["assets/dev/tutorial-dsh.webp"] = (WIKI + "clip-for-dsh-1.jpg", "webp", 1200, {"quality": 78})


def fetch(url):
    req = urllib.request.Request(url, headers=HEADERS)
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def icon(img):
    """Square icon of the device: crop to the pixels that differ from the
    corner background, drop that background to transparency, pad to a square."""
    img = img.convert("RGB")
    bg = img.getpixel((2, 2))
    px = img.load()
    w, h = img.size
    x0, y0, x1, y1 = w, h, 0, 0
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r, g, b = px[x, y]
            if abs(r - bg[0]) + abs(g - bg[1]) + abs(b - bg[2]) > 60:
                x0, y0 = min(x, x0), min(y, y0)
                x1, y1 = max(x, x1), max(y, y1)
    side = max(x1 - x0, y1 - y0)
    cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
    half = side // 2 + side // 20
    out = Image.new("RGBA", (2 * half, 2 * half), (0, 0, 0, 0))
    crop = img.crop((cx - half, cy - half, cx + half, cy + half)).convert("RGBA")
    cpx = crop.load()
    for y in range(crop.height):
        for x in range(crop.width):
            r, g, b, _ = cpx[x, y]
            dist = (abs(r - bg[0]) + abs(g - bg[1]) + abs(b - bg[2])) / 3
            cpx[x, y] = (r, g, b, 0 if dist < 6 else min(255, int((dist - 6) * 12)))
    out.paste(crop, (0, 0))
    return out.resize((128, 128), Image.LANCZOS)


def build(name, url, fmt, width, opts):
    raw = fetch(url)
    out = os.path.join(DOCS, name)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    if fmt == "copy":
        data = raw
    else:
        img = Image.open(io.BytesIO(raw))
        if fmt == "icon":
            img = icon(img)
        else:
            if opts.get("trim"):
                img = img.convert("RGBA")
                x0, y0, x1, y1 = img.getchannel("A").getbbox()
                m = max(x1 - x0, y1 - y0) // 25
                img = img.crop((max(0, x0 - m), max(0, y0 - m), min(img.width, x1 + m), min(img.height, y1 + m)))
                opts = {k: v for k, v in opts.items() if k != "trim"}
            if width and max(img.size) > width:
                s = width / max(img.size)
                img = img.resize((round(img.width * s), round(img.height * s)), Image.LANCZOS)
            if fmt == "webp":
                img = img.convert("RGBA" if "A" in img.getbands() else "RGB")
            elif fmt == "jpeg":
                img = img.convert("RGB")
        buf = io.BytesIO()
        if fmt == "webp":
            img.save(buf, "WEBP", method=6, **opts)
        elif fmt == "jpeg":
            img.save(buf, "JPEG", optimize=True, progressive=True, **opts)
        elif fmt == "png-pal":
            img.convert("RGB").convert("P", palette=Image.ADAPTIVE, colors=64).save(buf, "PNG", optimize=True)
        else:
            img.save(buf, "PNG", optimize=True)
        data = buf.getvalue()
    with open(out, "wb") as f:
        f.write(data)
    return name, len(data)


def main():
    wanted = sys.argv[1:]
    # A name selects every asset whose path contains it ("cli-", "favicon.png").
    todo = {k: v for k, v in ASSETS.items() if not wanted or any(w in k for w in wanted)}
    missing = [w for w in wanted if not any(w in k for k in ASSETS)]
    if missing:
        sys.exit(f"unknown asset: {', '.join(missing)}")
    total = 0
    with ThreadPoolExecutor(max_workers=6) as ex:
        for name, size in ex.map(lambda kv: build(kv[0], *kv[1]), todo.items()):
            total += size
            print(f"{size / 1024:8.1f} KiB  {name}")
    print(f"{len(todo)} files, {total / 1024 / 1024:.2f} MiB")


if __name__ == "__main__":
    main()
