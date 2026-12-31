#!/usr/bin/env python3
"""Send an image or host-rendered text to the Clip OLED. Requires Pillow."""
import argparse
import asyncio

from PIL import Image, ImageDraw, ImageFont

SIZE = (88, 48)


def render(args):
    frame = Image.new("L", SIZE)
    if args.image:
        with Image.open(args.image) as source:
            image = source.convert("RGBA")
            image.thumbnail(SIZE)
            frame.paste(image.convert("L"), ((88 - image.width) // 2, (48 - image.height) // 2),
                        image.getchannel("A"))
    else:
        draw = ImageDraw.Draw(frame)
        for size in range(40, 7, -1):
            font = ImageFont.truetype(args.font, size)
            l, t, r, b = draw.textbbox((0, 0), args.text, font=font)
            if 0 < r - l <= 88 and 0 < b - t <= 48:
                draw.text(((88 - r - l) // 2, (48 - b - t) // 2), args.text, font=font, fill=255)
                break
        else:
            raise ValueError("Text is empty or too large for the OLED")
    return frame


def commands(frame, seconds):
    for page in range(6):
        data = bytes(sum((frame.getpixel((x, page * 8 + bit)) >= 128) << bit
                         for bit in range(8)) for x in range(88))
        yield f"AT+BITMAP={seconds},{page},{data.hex()}"


async def send(address, lines):
    from _bootstrap import SDK_ROOT  # noqa: F401
    from clip import BleTransport, ClipClient

    async with ClipClient(BleTransport(address=address)) as device:
        for line in lines:
            await device.request(line)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--image", help="Light pixels on a dark background")
    source.add_argument("--text")
    parser.add_argument("--font", help="Font file containing all requested glyphs")
    parser.add_argument("--seconds", type=int, default=5)
    parser.add_argument("--address", help="BLE address. Omit to print commands only.")
    args = parser.parse_args()
    if args.text is not None and not args.font:
        parser.error("--text requires --font")
    if not 1 <= args.seconds <= 60:
        parser.error("--seconds must be 1 to 60")
    lines = list(commands(render(args), args.seconds))
    if args.address:
        asyncio.run(send(args.address, lines))
    else:
        print(*lines, sep="\n")


if __name__ == "__main__":
    main()
