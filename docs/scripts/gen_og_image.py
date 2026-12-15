#!/usr/bin/env python3
"""Generate the social preview image of the site (docs/public/images/og-image.jpg,
1200 x 630): the product render beside the title. Used for the og:image and
twitter:image tags of every page (.vitepress/config.mts).

    pip install pillow
    python3 scripts/gen_og_image.py

Change this script, never the image.
"""
import os

from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
DOCS = os.path.dirname(HERE)
OUT = os.path.join(DOCS, 'public', 'images', 'og-image.jpg')
FONT_DIR = '/usr/share/fonts/truetype/dejavu'

W, H = 1200, 630
BG = (14, 18, 14)
GREEN = (143, 209, 79)
GREY = (168, 178, 166)
WHITE = (245, 247, 244)


def font(name, size):
    return ImageFont.truetype(os.path.join(FONT_DIR, name), size)


def main():
    img = Image.new('RGB', (W, H), BG)
    # A soft green glow behind the product, top right.
    glow = Image.new('L', (W, H), 0)
    ImageDraw.Draw(glow).ellipse((520, -330, 1420, 570), fill=70)
    glow = glow.filter(ImageFilter.GaussianBlur(160))
    img = Image.composite(Image.new('RGB', (W, H), (44, 92, 24)), img, glow)

    hero = Image.open(os.path.join(DOCS, 'public', 'images', 'hero.webp')).convert('RGBA')
    scale = 530 / hero.height
    hero = hero.resize((round(hero.width * scale), 530), Image.LANCZOS)
    img.paste(hero, (W - hero.width - 70, (H - hero.height) // 2 + 6), hero)

    d = ImageDraw.Draw(img)
    d.rectangle((80, 150, 88, 470), fill=GREEN)
    d.text((124, 148), 'reSpeaker Clip', font=font('DejaVuSans-Bold.ttf', 68), fill=WHITE)
    d.text((126, 272), 'Open Wearable', font=font('DejaVuSans.ttf', 52), fill=GREEN)
    d.text((126, 338), 'AI Recorder', font=font('DejaVuSans.ttf', 52), fill=GREEN)
    d.text((126, 432), 'Documentation', font=font('DejaVuSans.ttf', 36), fill=GREY)
    d.text((126, 482), 'App  ·  Protocol  ·  SDKs  ·  Firmware',
           font=font('DejaVuSans.ttf', 30), fill=GREY)

    img.save(OUT, 'JPEG', quality=88, optimize=True, progressive=True)
    print('wrote', OUT, os.path.getsize(OUT), 'bytes')


if __name__ == '__main__':
    main()
