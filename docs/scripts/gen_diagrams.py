#!/usr/bin/env python3
"""Generate the SVG diagrams of the documentation.

    python3 docs/scripts/gen_diagrams.py [--only NAME ...] [--theme light|dark] [--out DIR]

Every diagram is one function that draws with a small canvas helper and
writes docs/assets/diagrams/<name>.svg. The output is deterministic (no
dates, no random ids), so regenerated diagrams produce clean diffs.

Each SVG carries its own style sheet: colours are CSS variables with a
`prefers-color-scheme: dark` override, so a diagram adapts to the viewer's
theme both on the website and when GitHub renders it. `--theme light|dark`
writes the same drawing with fixed colours instead — meant for rasterising a
preview (cairosvg does not understand media queries or CSS variables):

    python3 docs/scripts/gen_diagrams.py --only ecosystem --theme dark --out /tmp/x
    cairosvg /tmp/x/ecosystem.svg -o /tmp/x/ecosystem.png
"""
import argparse
import html
import os

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "assets", "diagrams")

LIGHT = dict(
    bg="#ffffff", box="#f6f8fa", soft="#eef3ea", hi="#e2f0d3", grp="#fbfcfd",
    line="#9aa4ae", text="#1f2328", muted="#59636e", brand="#3f7d1c",
)
DARK = dict(
    bg="#16181d", box="#20242b", soft="#1a231e", hi="#1c2b14", grp="#191c21",
    line="#626d79", text="#e7e9ec", muted="#a0aab5", brand="#8fd14f",
)

FONT = ("-apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, 'Helvetica Neue', "
        "Arial, 'Noto Sans', sans-serif")
MONO = ("ui-monospace, 'SFMono-Regular', Consolas, 'Liberation Mono', Menlo, "
        "'Courier New', monospace")

# class -> (property, variable) for the style sheet
RULES = [
    ("bg", "fill", "bg"),
    ("card", "fill", "bg"),
    ("box", "fill", "box"),
    ("soft", "fill", "soft"),
    ("hi", "fill", "hi"),
    ("grp", "fill", "grp"),
    ("t", "fill", "text"),
    ("t2", "fill", "muted"),
    ("tb", "fill", "brand"),
    ("ln", "stroke", "line"),
    ("lnb", "stroke", "brand"),
    ("lnm", "stroke", "muted"),
    ("mk", "fill", "line"),
    ("mkb", "fill", "brand"),
    ("mkm", "fill", "muted"),
]


def esc(s):
    return html.escape(s, quote=True)


def tw(s, size, bold=False, mono=False):
    """Estimated width of a string — enough to keep text inside its box."""
    if mono:
        return len(s) * 0.61 * size
    w = 0.0
    for ch in s:
        if ch in "iljtfrI.,:;'|!()[]/\\ ":
            w += 0.33
        elif ch in "mwMW@%":
            w += 0.92
        elif ch in "→⇄×·—–":
            w += 0.66
        elif ch.isupper():
            w += 0.72
        elif ch.isdigit():
            w += 0.63
        else:
            w += 0.59
    return w * size * (1.10 if bold else 1.0)


class Canvas:
    def __init__(self, name, w, h, title, desc, theme="auto"):
        self.name, self.w, self.h, self.theme = name, w, h, theme
        self.title, self.desc = title, desc
        self.parts = []
        self.markers = set()
        self._marker_seq = 0

    # --- primitives --------------------------------------------------------
    def add(self, s):
        self.parts.append(s)

    def rect(self, x, y, w, h, cls="box", rx=10, dash=None, extra=""):
        d = f' stroke-dasharray="{dash}"' if dash else ""
        self.add(f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" rx="{rx}" '
                 f'class="{cls}"{d}{extra}/>')

    def text(self, x, y, s, size=15, anchor="middle", cls="t", bold=False, mono=False,
             italic=False, raw=False):
        attrs = f'x="{x:.1f}" y="{y:.1f}" font-size="{size}" text-anchor="{anchor}"'
        if bold:
            attrs += ' font-weight="600"'
        if mono:
            attrs += f' font-family="{MONO}"'
        if italic:
            attrs += ' font-style="italic"'
        body = s if raw else esc(s)
        self.add(f'<text {attrs} class="{cls}">{body}</text>')
        return y

    def block_top(self, cx, top, lines, size=15, gap=3, cls="t", bold=False, mono=False):
        """Draw centred text whose top edge is `top`; returns the block height."""
        lines = lines if isinstance(lines, (list, tuple)) else [lines]
        for i, s in enumerate(lines):
            self.text(cx, top + size * 0.8 + i * (size + gap), s, size, "middle", cls, bold, mono)
        return len(lines) * (size + gap) - gap

    def block(self, cx, cy, lines, size=15, gap=3, cls="t", bold=False, mono=False):
        """Centred multi-line text; returns (width, height) of the block."""
        lines = lines if isinstance(lines, (list, tuple)) else [lines]
        h = len(lines) * (size + gap) - gap
        self.block_top(cx, cy - h / 2, lines, size, gap, cls, bold, mono)
        return max(tw(s, size, bold, mono) for s in lines), h

    @staticmethod
    def fit(lines, maxw, size, bold=False, mono=False):
        """Largest font size (down to 10.5) at which every line fits in maxw."""
        while size > 10.5 and max(tw(s, size, bold, mono) for s in lines) > maxw:
            size -= 0.5
        return size

    def label(self, x, y, s, size=12.5, cls="t2", anchor="middle", bold=False, mono=False,
              pad=4):
        """Text on top of a line: a background card keeps it readable."""
        w = tw(s, size, bold, mono)
        ax = {"middle": x - w / 2, "start": x, "end": x - w}[anchor]
        self.rect(ax - pad, y - size * 0.78 - pad / 2, w + 2 * pad, size * 1.0 + pad,
                  cls="card", rx=4)
        self.text(x, y, s, size, anchor, cls, bold, mono)

    def path(self, d, cls="ln", head=None, dash=None, tail=None, width=None):
        dash_attr = f' stroke-dasharray="{dash}"' if dash else ""
        w_attr = f' stroke-width="{width}"' if width else ""
        attrs = ""
        if head:
            attrs += f' marker-end="url(#{self._marker(head)})"'
        if tail:
            attrs += f' marker-start="url(#{self._marker(tail, start=True)})"'
        self.add(f'<path d="{d}" fill="none" class="{cls}"{dash_attr}{w_attr}{attrs} '
                 f'stroke-linecap="round" stroke-linejoin="round"/>')

    def _marker(self, kind, start=False):
        """kind is a class among ln / lnb / lnm; arrow heads are defined per canvas."""
        mk = {"ln": "mk", "lnb": "mkb", "lnm": "mkm"}[kind]
        self.markers.add((mk, start))
        return f"{self.name}-{mk}-{'s' if start else 'e'}"

    def link(self, x1, y1, x2, y2, cls="ln", head=True, dash=None, tail=False):
        """Straight arrow from (x1,y1) to (x2,y2)."""
        self.path(f"M{x1:.1f} {y1:.1f} L{x2:.1f} {y2:.1f}", cls,
                  head=cls if head else None, dash=dash, tail=cls if tail else None)

    def elbow(self, pts, cls="ln", head=True, dash=None, tail=False):
        d = "M%.1f %.1f" % pts[0] + "".join(" L%.1f %.1f" % p for p in pts[1:])
        self.path(d, cls, head=cls if head else None, dash=dash, tail=cls if tail else None)

    def curve(self, d, cls="ln", head=True, dash=None):
        self.path(d, cls, head=cls if head else None, dash=dash)

    def box(self, x, y, w, h, lines=None, sub=None, cls="box", size=15, sub_size=12.5,
            rx=10, dash=None, mono=False, bold=True, sub_cls="t2"):
        """A rounded box: a bold title and an optional muted block under it, centred."""
        self.rect(x, y, w, h, cls, rx, dash)
        title = [s for s in (lines if isinstance(lines, (list, tuple)) else [lines]) if s]
        subl = list(sub) if sub else []
        size = self.fit(title, w - 22, size, bold, mono)
        if subl:
            sub_size = self.fit(subl, w - 22, sub_size)
        th = len(title) * (size + 3) - 3
        sh = len(subl) * (sub_size + 3) - 3
        gap_ts = 8 if subl else 0
        top = y + (h - th - gap_ts - sh) / 2
        if title:
            self.block_top(x + w / 2, top, title, size, 3, "t", bold, mono)
        if subl:
            self.block_top(x + w / 2, top + th + gap_ts, subl, sub_size, 3, sub_cls)

    def chip(self, x, y, s, size=13, cls="soft", pad_x=10, h=26, bold=False, mono=False):
        """A small pill with one line of text; returns (x, y, w, h)."""
        w = tw(s, size, bold, mono) + 2 * pad_x
        self.rect(x, y, w, h, cls, rx=h / 2)
        self.text(x + w / 2, y + h / 2 + size * 0.35, s, size, "middle", "t", bold, mono)
        return x, y, w, h

    def chips(self, x, y, items, size=13, gap=8, **kw):
        for s in items:
            x, y, w, h = self.chip(x, y, s, size, **kw)
            x += w + gap

    def caption(self, x, y, s, size=12.5, anchor="start", cls="t2", italic=True):
        self.text(x, y, s, size, anchor, cls, italic=italic)

    def heading(self, x, y, s, size=13, anchor="start"):
        self.text(x, y, s, size, anchor, "tb", bold=True)

    # --- output ------------------------------------------------------------
    def style(self):
        if self.theme == "auto":
            head = ":root{%s}@media (prefers-color-scheme:dark){:root{%s}}" % (
                "".join(f"--{k}:{v};" for k, v in LIGHT.items()),
                "".join(f"--{k}:{v};" for k, v in DARK.items()))
            body = "".join(f".{c}{{{p}:var(--{v})}}" for c, p, v in RULES)
        else:
            c = LIGHT if self.theme == "light" else DARK
            head = ""
            body = "".join(f".{c_}{{{p}:{c[v]}}}" for c_, p, v in RULES)
        return (f"<style>{head}text{{font-family:{FONT}}}"
                f".ln,.lnb,.lnm{{stroke-width:1.5;fill:none}}{body}</style>")

    def svg(self):
        defs = []
        for mk, start in sorted(self.markers):
            if start:
                shape, ref, orient = "M10 0 L0 5 L10 10 z", 1, "auto-start-reverse"
            else:
                shape, ref, orient = "M0 0 L10 5 L0 10 z", 9, "auto"
            defs.append(
                f'<marker id="{self.name}-{mk}-{"s" if start else "e"}" viewBox="0 0 10 10" '
                f'refX="{ref}" refY="5" markerWidth="7" markerHeight="7" markerUnits="strokeWidth" '
                f'orient="{orient}"><path d="{shape}" class="{mk}"/></marker>')
        n = self.name
        return (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {self.w} {self.h}" '
                f'width="100%" role="img" aria-labelledby="{n}-t {n}-d">\n'
                f'<title id="{n}-t">{esc(self.title)}</title>\n'
                f'<desc id="{n}-d">{esc(self.desc)}</desc>\n'
                f'{self.style()}\n<defs>{"".join(defs)}</defs>\n'
                f'<rect x="0" y="0" width="{self.w}" height="{self.h}" class="card" rx="14"/>\n'
                + "\n".join(self.parts) + "\n</svg>\n")

    def save(self, out):
        os.makedirs(out, exist_ok=True)
        with open(os.path.join(out, self.name + ".svg"), "w", encoding="utf-8") as f:
            f.write(self.svg())


DIAGRAMS = {}


def diagram(name, w, h, title, desc):
    def deco(fn):
        DIAGRAMS[name] = (fn, w, h, title, desc)
        return fn
    return deco


# ---------------------------------------------------------------------------
# Product
# ---------------------------------------------------------------------------

@diagram("user-workflow", 960, 310, "From speech to structured notes",
         "Five steps: record on the Clip, sync to a phone or computer, transcribe with a "
         "speech-to-text service, summarize with a language model, keep and export.")
def user_workflow(c):
    steps = [
        ("Record", "on the Clip", "Action Button"),
        ("Sync", "phone or computer", "Bluetooth · Wi-Fi · USB"),
        ("Transcribe", "speech-to-text", "cloud or your own server"),
        ("Summarize", "language model", "with a template"),
        ("Keep", "on the phone", "play · trim · export"),
    ]
    w, h, gap = 164, 96, 26
    x0 = (c.w - (5 * w + 4 * gap)) / 2
    y = 98
    xs = []
    for i, (title, l2, l3) in enumerate(steps):
        x = x0 + i * (w + gap)
        c.box(x, y, w, h, [title], [l2], cls="hi" if i < 2 else "box", size=17)
        c.text(x + w / 2, y + h + 26, l3, 12.5, "middle", "t2")
        c.text(x + 12, y - 10, str(i + 1), 13, "start", "tb", bold=True)
        xs.append(x)
        if i:
            c.link(xs[i - 1] + w + 3, y + h / 2, x - 3, y + h / 2, "lnb")
    split = xs[0] + w + gap / 2
    c.heading(24, 44, "On the device")
    c.heading(split + 14, 44, "In the app, in an SDK or in your own code")
    c.path(f"M{split:.1f} 56 V{y - 8}", "lnm", dash="4 5")
    c.caption(24, c.h - 20,
              "The Clip only records. Transcription and summaries run wherever you choose.")


@diagram("ecosystem", 960, 560, "The reSpeaker Clip ecosystem",
         "The Clip in the centre, connected over Bluetooth and Wi-Fi to the SenseCraft Voice "
         "app and to computers running the Python SDK, over USB to its charging base, and "
         "through the app or your own code to speech-to-text and language-model services.")
def ecosystem(c):
    dw, dh = 230, 110
    dx, dy = (c.w - dw) / 2, 238
    c.box(dx, dy, dw, dh, ["reSpeaker Clip"], ["nRF5340 + nRF7002", "records Opus on its own storage"],
          cls="hi", size=19)
    pw, ph = 222, 116
    px, py = 22, 232
    rx = c.w - 22 - pw
    c.box(px, py, pw, ph, ["Phone"], ["SenseCraft Voice app", "pair · sync · transcribe"], size=17)
    c.box(rx, py, pw, ph, ["Computer / server"], ["Python SDK · CLI", "sync server · your code"], size=17)

    # phone <-> clip, computer <-> clip: two links each
    for side in ("left", "right"):
        if side == "left":
            x_from, x_to = px + pw + 3, dx - 3
            top, bot = (py + 26, dy + 24), (py + 74, dy + 72)
            names = ("Bluetooth LE", "Wi-Fi")
        else:
            x_from, x_to = rx - 3, dx + dw + 3
            top, bot = (py + 26, dy + 24), (py + 74, dy + 72)
            names = ("Wi-Fi UDP 8089", "USB serial")
        c.link(x_from, top[0], x_to, top[1], "lnb", tail=True)
        c.link(x_from, bot[0], x_to, bot[1], "lnb", tail=True, dash="5 4")
        lx = (x_from + x_to) / 2
        c.label(lx, top[0] - 16, names[0], cls="t")
        c.label(lx, bot[0] + 26, names[1], cls="t")

    # charging base
    bw, bh = 230, 76
    bx, by = dx, 436
    c.box(bx, by, bw, bh, ["Charging base"], ["USB-C: power and USB data"], size=17)
    c.link(dx + dw / 2, by - 3, dx + dw / 2, dy + dh + 3, "ln", tail=True)
    c.label(dx + dw / 2 + 10, by - 44, "4-pin magnetic contacts", anchor="start")

    # AI services
    aw, ah = 470, 92
    ax, ay = (c.w - aw) / 2, 28
    c.box(ax, ay, aw, ah, ["AI services"], ["speech-to-text · language model · account"],
          cls="soft", size=17)
    c.link(px + pw / 2 + 30, py - 3, ax + 100, ay + ah + 3, "lnm", dash="5 4", tail=True)
    c.link(rx + pw / 2 - 30, py - 3, ax + aw - 100, ay + ah + 3, "lnm", dash="5 4", tail=True)
    c.label(px + pw / 2 + 24, py - 54, "HTTPS through the app's backend", anchor="start")
    c.label(rx + pw / 2 - 24, py - 54, "your code calls its own providers", anchor="end")

    for name, note, x, y in [("Bluetooth LE", "control and small transfers", 22, 526),
                              ("Wi-Fi", "bulk download: the Clip's own access point or your router", 320, 526),
                              ("USB", "serial AT port and the storage as a drive", 22, 548)]:
        c.heading(x, y, name, size=12.5)
        c.text(x + tw(name, 12.5, True) + 10, y, note, 12.5, "start", "t2")


@diagram("hardware-blocks", 960, 740, "Hardware block diagram",
         "nRF5340 application core with its peripherals (two PDM microphones, OLED, microSD, "
         "SPI flash, USB, button), the network core as BLE controller, the nRF7002 Wi-Fi chip "
         "on QSPI, and the nPM1300 power manager with battery and vibration motor.")
def hardware_blocks(c):
    # MCU frame with its two cores
    mx, my, mw = 392, 34, 268
    ax, aw = mx + 14, mw - 28
    ay, ah = my + 40, 226
    ny, nh = ay + ah + 34, 118
    mh = ny + nh + 16 - my
    c.rect(mx, my, mw, mh, "grp", rx=14)
    c.heading(mx + 14, my + 24, "nRF5340")
    c.box(ax, ay, aw, ah, ["Application core"], ["audio · storage · display", "AT server · power management"],
          cls="hi", size=16)
    c.box(ax, ny, aw, nh, ["Network core"], ["BLE 5.3 controller"], size=16)
    c.link(ax + aw / 2, ay + ah + 3, ax + aw / 2, ny - 3, "ln", tail=True)
    c.text(ax + aw / 2 - 8, ay + ah + 25, "IPC, shared RAM", 12, "end", "t2")

    # Wi-Fi chip
    wx, wy, ww, wh = 752, 92, 186, 150
    c.box(wx, wy, ww, wh, ["nRF7002"], ["Wi-Fi 6, 2.4 and 5 GHz", "access point or station"],
          cls="hi", size=16)
    c.link(ax + aw + 3, ay + 66, wx - 3, wy + wh / 2 - 24, "lnb", tail=True)
    c.label((ax + aw + wx) / 2 + 6, ay + 66 - 16, "QSPI", cls="t")
    c.link(ax + aw + 3, ny + 30, wx - 3, wy + wh / 2 + 34, "lnm", tail=True, dash="4 5")
    c.text(ax + aw + 16, ny + 6, "coexistence", 12, "start", "t2", italic=True)
    c.text(ax + aw + 16, ny + 21, "(PTA pins)", 12, "start", "t2", italic=True)
    c.caption(wx + ww / 2, wy + wh + 26, "antenna shared with BLE", anchor="middle")

    # peripherals on the left, wired to the application core through a trunk
    per = [
        ("PDM microphones ×2", "16 kHz, 360° pickup", "PDM", "hi"),
        ("Action button", "press and hold gestures", "GPIO", "box"),
        ("OLED display", "CH1115, 88 × 48", "I²C2", "box"),
        ("microSD card", "recordings, FAT32", "SPI4", "box"),
        ("SPI flash, 8 MB", "settings · update slots", "SPI3", "box"),
        ("USB", "serial port · mass storage", "USB", "box"),
    ]
    px, pw, ph = 22, 232, 64
    trunk = ax - 46
    for i, (title, sub, bus, cls) in enumerate(per):
        y = 52 + i * (ph + 12)
        c.box(px, y, pw, ph, [title], [sub], cls=cls, size=15)
        ty = ay + 24 + i * (ah - 48) / (len(per) - 1)
        c.elbow([(px + pw + 3, y + ph / 2), (trunk, y + ph / 2), (trunk, ty), (ax - 3, ty)], "ln")
        c.text(px + pw + 10, y + ph / 2 - 10, bus, 12, "start", "t2", mono=True)

    # power
    bx, by, bw, bh = 22, mh + my + 44, 638, 70
    c.box(bx, by, bw, bh, ["nPM1300 power manager"],
          ["charger · fuel gauge interface", "BUCK1 3.3 V motor · BUCK2 3.3 V main rail · "
           "LDO1 1.8 V microphones · LDO2 3.3 V SD card"], cls="soft", size=16)
    c.link(bx + bw - 70, by - 3, bx + bw - 70, my + mh + 3, "ln", tail=True)
    c.text(bx + bw - 62, by - 20, "I²C1", 12, "start", "t2", mono=True)
    c.box(bx, by + bh + 34, 190, 62, ["Li-Po battery"], ["charged on the base"], size=15)
    c.box(bx + 214, by + bh + 34, 210, 62, ["Vibration motor"], ["driven by BUCK1"], size=15)
    c.link(bx + 95, by + bh + 31, bx + 95, by + bh + 3, "ln", tail=True)
    c.link(bx + 319, by + bh + 31, bx + 319, by + bh + 3, "ln")
    c.box(wx, by, 186, bh + 96, ["GPIO-switched rails"], ["oled_vdd · rfsw_vdd", "flash_vdd",
          "PDM level shifter"], cls="soft", size=15)
    c.link(bx + bw + 3, by + bh / 2, wx - 3, by + bh / 2, "ln", head=False)
    c.caption(22, c.h - 12, "Not shown: the UART0 debug console of the development boards.")


@diagram("audio-pipeline", 960, 400, "Audio pipeline",
         "Per 20 ms frame: PDM microphones L and R, delay-aligned merge, high-pass, integer AGC, "
         "limiter, optionally SpeexDSP noise suppression and dereverberation in enhanced mode, "
         "Opus encoding, then the SD card or the live BLE stream.")
def audio_pipeline(c):
    y, h = 118, 84
    stages = [("PDM mics", "L + R, 16 kHz"), ("Merge", "delay-aligned"), ("High-pass", "100 Hz"),
              ("AGC", "integer"), ("Limiter", "soft knee")]
    w, gap, wide = 112, 14, 170
    x = (c.w - (5 * w + wide + w + 6 * gap)) / 2
    xs = []
    for i, (t, s) in enumerate(stages):
        c.box(x, y, w, h, [t], [s], cls="hi" if i == 0 else "box", size=15)
        xs.append(x)
        x += w + gap
    lim_r = xs[4] + w
    nx = x
    c.box(nx, y, wide, h, ["Noise suppression", "+ dereverberation"], ["SpeexDSP, enhanced mode"],
          cls="soft", size=15, dash="6 4")
    ox = nx + wide + gap
    c.box(ox, y, w, h, ["Opus"], ["32 kbps mono"], cls="hi", size=15)
    for a, b in zip(xs + [nx], xs[1:] + [nx, ox]):
        c.link(a + w - 2 if a != nx else a + wide - 2, y + h / 2, b + 2, y + h / 2, "ln")
    # the normal mode skips the SpeexDSP stage
    c.curve(f"M{lim_r + 2:.1f} {y + 18} C{lim_r + 50:.1f} {y - 62}, {ox - 50:.1f} {y - 62}, "
            f"{ox - 2:.1f} {y + 18}", "lnm", dash="5 4")
    c.label((lim_r + ox) / 2, y - 46, "normal mode takes the direct path")
    # outputs
    sy = y + h + 54
    c.box(ox - w - 4 - 170 - 10, sy, 170, 74, ["SD card"], ["five-minute .opus files"], cls="hi", size=15)
    c.box(ox - 4, sy, w + 8, 74, ["Live stream"], ["RTC over BLE"], cls="hi", size=15)
    c.elbow([(ox + w / 2, y + h + 3), (ox + w / 2, sy - 22), (ox - w - 4 - 85, sy - 22),
             (ox - w - 4 - 85, sy - 3)], "ln")
    c.link(ox + w / 2, y + h + 3, ox + w / 2, sy - 3, "ln")
    c.heading(20, 42, "One frame every 20 ms: 320 samples per channel")
    c.caption(20, c.h - 18, "Bitrate and complexity are build-time settings (Kconfig); the recording mode is the only runtime switch.")


# ---------------------------------------------------------------------------
# Connections
# ---------------------------------------------------------------------------

@diagram("wifi-modes", 960, 430, "Wi-Fi modes: access point and router",
         "Left: in access-point mode a phone or computer joins the Clip's own network "
         "ClipAP_XXXX and reaches it at 192.168.4.1:8089. Right: in router mode the Clip joins "
         "the user's router and everything on that network reaches it at its leased address.")
def wifi_modes(c):
    # --- access-point mode -------------------------------------------------
    c.rect(14, 14, 460, 360, "grp", rx=14)
    c.heading(34, 44, "Access-point mode — the default")
    c.box(36, 150, 170, 84, ["Phone or computer"], ["joins the Clip's network"], size=15)
    c.box(288, 136, 168, 112, ["reSpeaker Clip"], ["ClipAP_XXXX", "192.168.4.1 : 8089"],
          cls="hi", size=15)
    c.link(209, 178, 285, 178, "lnb", tail=True)
    c.link(209, 206, 285, 206, "lnb", tail=True, dash="5 4")
    c.label(247, 164, "Wi-Fi", cls="t")
    c.text(372, 276, "password: generated per device", 12.5, "middle", "t2", italic=True)
    c.chips(36, 300, ["5-minute idle timeout", "one client", "15 % battery"], size=12.5)
    c.text(36, 358, "Used by the phone app's Fast Sync and by tools that join the Clip.", 12.5,
           "start", "t2", italic=True)

    # --- router mode -------------------------------------------------------
    c.rect(486, 14, 460, 360, "grp", rx=14)
    c.heading(506, 44, "Router mode — firmware 1.0.0 and later")
    c.box(636, 74, 160, 64, ["Router"], ["your network"], size=15)
    c.box(508, 220, 170, 96, ["reSpeaker Clip"], ["address from the router", "port 8089"],
          cls="hi", size=15)
    c.box(760, 220, 170, 96, ["Phone · computer", "sync server"], ["on the same network"], size=15)
    c.link(676, 141, 612, 217, "lnb", tail=True)
    c.link(756, 141, 822, 217, "lnb", tail=True)
    c.label(650, 176, "joins (AT+WSTA)", anchor="end")
    c.chips(508, 336, ["same 5-minute timeout", "prefer 5 GHz"], size=12.5)
    c.text(508, 372, "For servers and your own clients: nothing has to leave its network.", 12.5,
           "start", "t2", italic=True)
    c.text(c.w / 2, 412, "Same protocol and same port in both modes — only the address changes.",
           13, "middle", "t2", italic=True)


@diagram("sync-paths", 960, 470, "How the app syncs a recording",
         "Sequence between the SenseCraft Voice app and the Clip: the app reads the Wi-Fi "
         "credentials over Bluetooth and switches the access point on, joins it, pulls the "
         "files over UDP, then returns to Bluetooth and deletes the verified copy on the device.")
def sync_paths(c):
    ax, cx = 250, 710
    c.box(ax - 110, 24, 220, 60, ["Phone app"], ["SenseCraft Voice"], cls="hi", size=16)
    c.box(cx - 110, 24, 220, 60, ["reSpeaker Clip"], [], cls="hi", size=16)
    def band(y, h, name, note):
        c.rect(22, y, c.w - 44, h, "soft", rx=8)
        c.heading(36, y + 22, name, size=13)
        c.text(c.w - 36, y + 22, note, 12.5, "end", "t2", italic=True)

    bands = [(100, 110, "Bluetooth", "read the network, switch it on"),
             (222, 124, "Wi-Fi", "the Clip is the access point; UDP port 8089"),
             (358, 84, "Bluetooth again", "after merging the files")]
    for y, h, name, note in bands:
        band(y, h, name, note)
    c.path(f"M{ax} 87 V420", "lnm", dash="4 5")
    c.path(f"M{cx} 87 V420", "lnm", dash="4 5")

    def msg(y, s, right=True, cls="lnb", dash=None):
        x1, x2 = (ax, cx) if right else (cx, ax)
        c.link(x1 + 14, y, x2 - 14, y, cls, dash=dash)
        c.label((x1 + x2) / 2, y - 14, s, cls="t")

    msg(136, "AT+WIFI?  ·  AT+WIFI=on")
    msg(166, "SSID, password, 192.168.4.1:8089", right=False)
    c.label(ax + 22, 196, "stop BLE, join ClipAP_XXXX", anchor="start", cls="t2")
    msg(258, "AT+DOWNLOAD=<session>", cls="ln")
    msg(288, "FILE_START · DATA … · FILE_END", right=False, cls="ln")
    msg(318, "FILE_ACK — CRC32 verified", cls="ln")
    msg(394, "AT+DELETE=<session>", right=True)
    c.label((ax + cx) / 2, 412, "the device copy is removed once the phone holds it", cls="t2")
    c.text(c.w / 2, 458, "Small recordings take the Bluetooth path throughout — same commands, "
                         "no Wi-Fi.", 12.5, "middle", "t2", italic=True)


@diagram("transports", 960, 520, "One AT command set over three transports",
         "Three clients — a phone over BLE GATT, a computer over Wi-Fi UDP, a serial terminal "
         "over USB CDC — all feed one AT server, whose handlers post to the event system; the "
         "JSON answer returns on the transport the command came from.")
def transports(c):
    cx0, cw = 22, 170
    tx0, tw_ = 236, 190
    sx0, sw = 510, 180
    hx0, hw = 726, 212
    rows = [
        (40, ["Phone"], ["SenseCraft Voice app", "mobile SDKs"], ["BLE GATT"],
         ["service 6E400001", "CMD: AT lines written", "RESP: JSON notified", "FILE_DATA: file frames"]),
        (196, ["Computer / server"], ["Python SDK · CLI", "sync server"], ["Wi-Fi UDP"],
         ["port 8089", "plain-text AT lines", "binary file frames"]),
        (352, ["Serial terminal"], ["any terminal program"], ["USB CDC"],
         ["line-based AT commands", "virtual serial port"]),
    ]
    for y, client, csub, trans, tsub in rows:
        c.box(cx0, y, cw, 112, client, csub, size=16)
        c.box(tx0, y, tw_, 112, trans, tsub, cls="hi", size=16)
        c.link(cx0 + cw + 3, y + 56, tx0 - 3, y + 56, "lnb", tail=True)
    c.box(sx0, 150, sw, 150, ["AT server"], ["one queue", "parse · dispatch", "one JSON contract"],
          size=17)
    for y in (96, 252, 408):
        c.elbow([(tx0 + tw_ + 3, y), (sx0 - 44, y), (sx0 - 44, 225), (sx0 - 3, 225)], "ln", tail=True)
    c.box(hx0, 150, hw, 150, ["Command handlers"],
          ["recording · sessions", "configuration · Wi-Fi", "events to the state machine"],
          size=17)
    c.link(sx0 + sw + 3, 225, hx0 - 3, 225, "lnb", tail=True)
    c.label((sx0 + sw + hx0) / 2, 213, "calls", cls="t")
    c.text(cx0, 492, "Every arrow works both ways: the JSON answer returns on the transport "
                    "the command came from.", 12.5, "start", "t2", italic=True)
    c.text(cx0, 510, "USB is a command channel only: file downloads go over BLE or UDP.",
           12.5, "start", "t2", italic=True)


@diagram("state-machine", 960, 570, "Device state machine",
         "States and transitions of the Clip firmware: UNINITIALIZED boots to IDLE; START goes "
         "to RECORDING, STOP back to IDLE; PAUSE and RESUME between RECORDING and PAUSED; "
         "WIFI_ON from IDLE goes to WIFI_SYNC and WIFI_OFF returns, while Wi-Fi is refused "
         "while a recording runs or is paused. TRANSMITTING, ERROR and OTA are defined in the "
         "table but not entered by the 1.0.0 application.")
def state_machine(c):
    def node(x0, y0, w, h, name, sub=None, cls="hi", dash=None, size=16):
        c.box(x0, y0, w, h, [name], sub, cls=cls, size=size, dash=dash)
        return x0, y0, w, h

    # main states: (x, y, w, h)
    idle = node(355, 218, 150, 64, "IDLE")
    rec = node(640, 118, 180, 64, "RECORDING")
    paused = node(655, 318, 150, 64, "PAUSED")
    wifi = node(85, 218, 170, 64, "WIFI_SYNC")
    uninit = node(80, 82, 180, 56, "UNINITIALIZED", cls="box", size=14)

    c.link(uninit[0] + 155, uninit[1] + 59, idle[0] + 45, idle[1] - 3, "lnb")
    c.label(330, 172, "boot finished", cls="t")
    c.link(idle[0] + 140, idle[1] + 8, rec[0] - 3, rec[1] + 50, "lnb")
    c.label(560, 176, "START", cls="t", bold=True)
    c.link(rec[0] + 22, rec[1] + 67, idle[0] + 153, idle[1] + 44, "ln")
    c.label(604, 230, "STOP", cls="t")
    c.link(rec[0] + 60, rec[1] + 67, paused[0] + 45, paused[1] - 3, "ln")
    c.link(paused[0] + 105, paused[1] - 3, rec[0] + 120, rec[1] + 67, "ln")
    c.label(rec[0] + 48, 250, "PAUSE", anchor="end", cls="t")
    c.label(rec[0] + 132, 250, "RESUME", anchor="start", cls="t")
    c.link(paused[0] - 3, paused[1] + 18, idle[0] + 153, idle[1] + 58, "ln")
    c.label(584, 322, "STOP", cls="t")
    c.link(idle[0] - 3, idle[1] + 16, wifi[0] + 173, wifi[1] + 16, "lnb")
    c.link(wifi[0] + 173, wifi[1] + 48, idle[0] - 3, idle[1] + 48, "ln")
    c.label(300, 222, "WIFI_ON", cls="t")
    c.label(300, 296, "WIFI_OFF", cls="t")
    # No PAUSED -> WIFI_SYNC: Wi-Fi is refused while a recording runs or is
    # paused (clip_event.c transition_table), as in RECORDING.
    c.text(c.w - 22, 404, "Wi-Fi is refused while a recording runs or is paused.", 12, "end", "t2", italic=True)
    c.text(c.w - 22, 422, "In WIFI_SYNC, only AT+START=rtc (non-enhanced) runs.", 12, "end", "t2", italic=True)
    # bookmark: a self-loop on RECORDING
    c.curve(f"M{rec[0] + 50} {rec[1] - 3} C{rec[0] + 50} {rec[1] - 70}, {rec[0] + 140} "
            f"{rec[1] - 70}, {rec[0] + 140} {rec[1] - 3}", "ln")
    c.label(rec[0] + 95, rec[1] - 76, "MARK: bookmark", cls="t")

    # states of the table that the application does not enter
    c.text(22, 40, "Dashed boxes: defined in the transition table, not entered by the "
                   "1.0.0 application.", 12.5, "start", "t2", italic=True)
    tr = node(35, 476, 150, 52, "TRANSMITTING", cls="soft", dash="6 4", size=14)
    err = node(305, 476, 130, 52, "ERROR", cls="soft", dash="6 4", size=14)
    ota = node(535, 476, 130, 52, "OTA", cls="soft", dash="6 4", size=14)
    c.elbow([(tr[0] + 100, tr[1] - 3), (tr[0] + 100, wifi[1] + 67)], "lnm", dash="4 5")
    c.text(tr[0] + 108, 330, "WIFI_ON", 12, "start", "t2")
    c.link(err[0] + 80, err[1] - 3, idle[0] + 75, idle[1] + 67, "lnm", dash="4 5")
    c.text(err[0] + 70, 446, "START", 12, "end", "t2")
    c.elbow([(ota[0] + 65, ota[1] - 3), (ota[0] + 65, 440), (idle[0] + 125, 440),
             (idle[0] + 125, idle[1] + 67)], "lnm", dash="4 5")
    c.text(ota[0] + 73, 434, "OTA_DONE", 12, "start", "t2")
    c.text(c.w - 22, 548, "In IDLE, STATUS_SHOW, USB and OTA events keep the state; "
                          "OTA reports progress without changing it.", 12, "end", "t2", italic=True)


# ---------------------------------------------------------------------------
# Protocols
# ---------------------------------------------------------------------------

def sequence(c, actors, y0, y1):
    """Header boxes and lifelines for a sequence diagram; returns {name: x}."""
    xs = {}
    n = len(actors)
    for i, (name, sub) in enumerate(actors):
        x = c.w * (i + 1) / (n + 1)
        c.box(x - 115, 22, 230, 60, [name], [sub] if sub else None, cls="hi", size=16)
        c.path(f"M{x:.1f} 85 V{y1}", "lnm", dash="4 5")
        xs[name] = x
    return xs


def band(c, y, h, name, note=""):
    c.rect(22, y, c.w - 44, h, "soft", rx=8)
    c.heading(36, y + 22, name, size=13)
    if note:
        c.text(c.w - 36, y + 22, note, 12.5, "end", "t2", italic=True)


def message(c, x1, x2, y, s, cls="ln", dash=None):
    """Horizontal message between two lifelines; x1 -> x2 gives the direction."""
    sgn = 1 if x2 > x1 else -1
    c.link(x1 + 12 * sgn, y, x2 - 12 * sgn, y, cls, dash=dash)
    c.label((x1 + x2) / 2, y - 14, s, cls="t", mono=False)


@diagram("ble-transfer-sequence", 960, 440, "BLE file transfer",
         "Sequence between a client and the Clip: AT+DOWNLOAD starts the transfer, then per "
         "file FILE_START, DATA frames, FILE_END with the CRC32, and finally TRANSFER_DONE. "
         "An interrupted transfer resumes from a given file.")
def ble_transfer_sequence(c):
    x = sequence(c, [("Client", "app or SDK"), ("reSpeaker Clip", None)], 100, 400)
    a, b = x["Client"], x["reSpeaker Clip"]
    message(c, a, b, 122, "AT+DOWNLOAD=<session>[:<file>]", "lnb")
    message(c, b, a, 148, '{"ok":true,"data":{…}} on the Response characteristic', "lnb")
    band(c, 172, 150, "for every file of the session", "on the File Data characteristic")
    message(c, b, a, 202, "FILE_START — name and size")
    message(c, b, a, 230, "DATA seq 0, 1, 2 … — up to MTU − 8 bytes each")
    message(c, b, a, 258, "FILE_END — CRC32 of the whole file")
    c.label((a + b) / 2, 298, "the client checks the CRC32; BLE itself needs no ACK", cls="t2")
    message(c, b, a, 352, "TRANSFER_DONE — session id and number of files", "lnb")
    c.text(c.w / 2, 396, "Interrupted?  AT+DOWNLOAD=<session>:0016.opus  continues with that file.",
           12.5, "middle", "t2", italic=True)
    c.text(c.w / 2, 424, "BLE has no per-frame CRC and no retransmission — the link layer "
                         "delivers; FILE_END's CRC32 is the end-to-end check.",
           12.5, "middle", "t2", italic=True)


@diagram("udp-transfer-sequence", 960, 540, "UDP file transfer",
         "Sequence between a client and the Clip over Wi-Fi: plain-text AT+DOWNLOAD, AT_RESP, "
         "then per file FILE_START, DATA frames with a per-frame CRC32, FILE_END, FILE_ACK — "
         "with a bitmap of missing frames on a mismatch — and TRANSFER_DONE.")
def udp_transfer_sequence(c):
    x = sequence(c, [("Client", "phone, computer or server"), ("reSpeaker Clip", "UDP port 8089")], 100, 500)
    a, b = x["Client"], x["reSpeaker Clip"]
    message(c, a, b, 120, "AT+DOWNLOAD=<session>  (plain text)", "lnb")
    message(c, b, a, 146, "AT_RESP — {\"ok\":true,…}", "lnb")
    band(c, 170, 258, "for every file of the session", "fire-and-forget DATA, one ACK per file")
    message(c, b, a, 200, "FILE_START — name and size")
    message(c, b, a, 228, "DATA seq 0 … n — up to 1024 bytes, per-frame CRC32")
    message(c, b, a, 256, "FILE_END — CRC32 of the whole file")
    message(c, a, b, 284, "FILE_ACK 0x00 — CRC OK", "lnb")
    message(c, a, b, 318, "FILE_ACK 0x01 + bitmap of the missing frames", "lnm", dash="5 4")
    message(c, b, a, 346, "only the missing DATA frames, then FILE_END again", "lnm", dash="5 4")
    message(c, a, b, 386, "HEARTBEAT every few seconds keeps the connection open", "lnm", dash="5 4")
    message(c, b, a, 460, "TRANSFER_DONE — session id and number of files", "lnb")
    c.text(c.w / 2, 512, "Dashed: only when frames were lost.  Without activity for 30 s the "
                         "device drops the connection.", 12.5, "middle", "t2", italic=True)


@diagram("rtc-lifecycle", 960, 470, "RTC live stream lifecycle",
         "Sequence between a Python application and the Clip: start_rtc sends AT+START=rtc, "
         "stream_rtc sends AT+DOWNLOAD for that session, the device sends STREAM_START and "
         "STREAM_DATA frames carrying Opus packets, stop_recording ends with STREAM_END.")
def rtc_lifecycle(c):
    x = sequence(c, [("Python app", "Python SDK"), ("reSpeaker Clip", None)], 100, 430)
    a, b = x["Python app"], x["reSpeaker Clip"]
    message(c, a, b, 122, "start_rtc()  →  AT+START=rtc", "lnb")
    message(c, b, a, 150, '{"ok":true,"data":{"session":"…"}}', "lnb")
    c.label(a + 40, 184, "microphones on, nothing sent yet", anchor="start", cls="t2")
    message(c, a, b, 218, "stream_rtc(session)  →  AT+DOWNLOAD=<session>", "lnb")
    c.label(a + 40, 252, "older queued audio is discarded", anchor="start", cls="t2")
    message(c, b, a, 288, "STREAM_START", "ln")
    band(c, 306, 64, "while the stream runs", "BLE or Wi-Fi UDP")
    message(c, b, a, 340, "STREAM_DATA × N — one Opus packet per frame, about every 20 ms", "ln")
    message(c, a, b, 398, "stop_recording()  →  AT+STOP", "lnb")
    message(c, b, a, 426, "STREAM_END", "ln")
    c.text(c.w / 2, 458, "Frames are dropped under backpressure, never retried.", 12.5,
           "middle", "t2", italic=True)


# ---------------------------------------------------------------------------
# Firmware
# ---------------------------------------------------------------------------

@diagram("firmware-layers", 960, 530, "Firmware layers",
         "Five layers, each depending only on the one below: application and events, services "
         "(transports, transfer, AT server, configuration), processing (audio, Opus, storage), "
         "drivers, and the Zephyr kernel with NCS.")
def firmware_layers(c):
    rows = [
        ("Application", "events and side effects",
         ["event dispatcher", "button", "display", "haptics", "main"]),
        ("Service", "moving bytes and settings",
         ["transport: BLE · UDP · USB", "file transfer", "AT server", "settings", "RTC stream"]),
        ("Processing", "audio and files",
         ["PDM capture", "merge + DSP", "SpeexDSP", "Opus encoder", "sessions on SD"]),
        ("Drivers", "the board",
         ["PDM", "OLED", "PMIC + fuel gauge", "SPI flash", "SD card", "nRF7002", "BLE (IPC)"]),
        ("Zephyr + NCS", "kernel and boot",
         ["threads · queues", "settings", "power management", "MCUboot"]),
    ]
    y, h, gap = 30, 82, 12
    for i, (name, sub, chips) in enumerate(rows):
        top = y + i * (h + gap)
        cls = "hi" if i == 0 else ("soft" if i == len(rows) - 1 else "box")
        c.rect(22, top, c.w - 44, h, cls, rx=12)
        c.text(40, top + 36, name, 17, "start", "t", bold=True)
        c.text(40, top + 58, sub, 12.5, "start", "t2", italic=True)
        x = 250
        for s in chips:
            _, _, w, _ = c.chip(x, top + (h - 30) / 2, s, size=13.5, cls="card", h=30)
            x += w + 8
    c.text(c.w / 2, c.h - 16, "A button press or an AT command becomes an event; only the "
                              "application layer changes the state and triggers side effects.",
           12.5, "middle", "t2", italic=True)


@diagram("threads", 960, 530, "Threads and how they talk",
         "The threads of the Clip firmware around the main event loop: the button driver and "
         "the AT server post events into an eight-slot queue; the audio thread (priority 0) "
         "encodes and writes to the SD card; transfer, UDP, RTC stream, Wi-Fi worker, display "
         "and shutdown work beside it, coordinated by semaphores and volatile flags. Stack "
         "sizes are the effective ones from prj.conf.")
def threads(c):
    labels = []

    def lab(*args, **kw):
        labels.append((args, kw))

    # row A
    c.box(22, 34, 220, 80, ["button driver"], ["press gestures"], size=15)
    c.box(310, 30, 340, 90, ["main — event loop"], ["clip_ev_msgq, 8 slots · state machine · UI"],
          cls="hi", size=17)
    c.box(718, 34, 220, 80, ["display"], ["prio 6 · 2 KB stack", "status bar, animations"], size=15)
    # row B
    c.box(22, 180, 220, 84, ["at_server"], ["prio 7 · 8 KB stack", "AT lines from BLE, UDP, USB"], size=15)
    c.box(310, 180, 340, 90, ["audio_rec"], ["prio 0 · 32 KB stack", "PDM → DSP → Opus, every 20 ms"],
          cls="hi", size=17)
    c.box(718, 180, 220, 84, ["wifi_worker"], ["prio 5 · 4 KB stack", "brings the AP or station up"], size=15)
    # row C
    c.box(22, 340, 220, 84, ["wifi_udp"], ["prio 5 · 2 KB stack", "AT and frames on port 8089"], size=15)
    c.box(310, 340, 340, 90, ["transfer"], ["prio 5 · 4 KB stack", "reads the SD card, sends, repairs"],
          cls="hi", size=17)
    c.box(718, 340, 220, 84, ["rtc_stream"], ["prio 4 · 2 KB stack", "live frames over BLE"], size=15)
    # row D
    c.box(22, 452, 220, 60, ["shutdown"], ["prio 1 · 4 KB stack"], size=15)

    # paths first, labels last (a label's card must sit on top of every line)
    c.link(245, 74, 307, 74, "lnb")
    lab(276, 60, "events", cls="t")
    c.link(653, 74, 715, 74, "ln")
    lab(684, 60, "UI events", cls="t")
    c.elbow([(200, 177), (200, 146), (350, 146), (350, 123)], "lnb")
    lab(262, 136, "sync events, one JSON answer", cls="t")
    c.link(480, 123, 480, 177, "ln", tail=True)
    lab(492, 154, "START / STOP, semaphores", anchor="start", cls="t")
    c.elbow([(653, 96), (700, 96), (700, 212), (715, 212)], "ln")
    c.elbow([(653, 246), (684, 246), (684, 382), (715, 382)], "ln")
    lab(676, 332, "queue", anchor="end", cls="t")
    c.link(560, 273, 560, 337, "ln", tail=True)
    lab(572, 309, "closed files · file-closed semaphore", anchor="start", cls="t")
    c.link(245, 382, 307, 382, "lnb", tail=True)
    lab(276, 368, "UDP", cls="t")
    c.elbow([(245, 482), (282, 482), (282, 108), (307, 108)], "lnm", dash="4 5")
    lab(276, 436, "power-off semaphore", anchor="end", cls="t2")
    for args, kw in labels:
        c.label(*args, **kw)
    c.text(c.w - 22, 516, "Lower number = higher priority.  Flags that cross threads are "
                          "volatile; semaphores signal “done”.", 12, "end", "t2", italic=True)


@diagram("storage-layout", 960, 470, "Where data is stored",
         "The microSD card holds the recordings in date/time buckets with session.json, "
         "marks.bin and numbered Opus files, plus the LOG folder. The 8 MB SPI flash holds the "
         "two firmware update slots and a LittleFS with the settings, the Bluetooth bonds and "
         "the serial-number mirror.")
def storage_layout(c):
    # --- SD card -----------------------------------------------------------
    c.rect(14, 14, 520, 430, "grp", rx=14)
    c.heading(34, 44, "microSD card — FAT32, about 2 GB")
    lines = [
        (0, "REC/", ""),
        (1, "20261209/", "day"),
        (2, "09 / 31 / 52", "hour · minute · second = one recording"),
        (3, "session.json", "duration, files, synced count"),
        (3, "marks.bin", "bookmarks"),
        (3, "0/0001.opus …", "five minutes of audio per file"),
        (0, "LOG/", "rotating log files (debug builds)"),
    ]
    y = 78
    for depth, name, note in lines:
        x = 38 + depth * 26
        if note:
            c.text(x, y, name, 14, "start", "t", bold=True, mono=True)
            c.text(x + tw(name, 14, True, True) + 14, y, note, 12.5, "start", "t2")
        else:
            c.text(x, y, name, 15, "start", "tb", bold=True, mono=True)
        y += 34
    c.text(38, 424, "Mounted only while needed; powered down after 45 s idle.", 12.5, "start",
           "t2", italic=True)

    # --- SPI flash ---------------------------------------------------------
    c.rect(546, 14, 400, 430, "grp", rx=14)
    c.heading(566, 44, "SPI flash — 8 MB")
    x0, w0 = 566, 360
    parts = [
        ("App update slot", "960 KB", "the new app image during an update", 960, "hi"),
        ("Net-core update slot", "256 KB", "the new BLE controller image", 256, "hi"),
        ("LittleFS", "6.8 MB", "settings · Bluetooth bonds · SN mirror", 6960, "soft"),
    ]
    total = sum(p[3] for p in parts)
    y = 66
    for name, size, note, n, cls in parts:
        h = 60 if n > 1000 else 56
        c.box(x0, y, w0, h, [f"{name} — {size}"], [note], cls=cls, size=15)
        y += h + 12
    c.text(566, 300, "Offsets", 13, "start", "tb", bold=True)
    for i, (yy, s) in enumerate([(322, "0x000000 — app image, 15 × 64 KB"),
                                 (344, "0x0F0000 — network-core image, 4 × 64 KB"),
                                 (366, "0x130000 — LittleFS, 109 × 64 KB")]):
        c.text(566, yy, s, 12.5, "start", "t2", mono=True)
    c.text(566, 424, "Serial-number backup page: internal flash, 0xFE000.", 12.5, "start",
           "t2", italic=True)


@diagram("flash-partitions", 960, 560, "Flash partitions",
         "Internal flash of the application core (1 MB): MCUboot 88 KB, then the 936 KB primary "
         "slot with the application, ending with the 4 KB serial-number page at 0xFE000. The "
         "external 8 MB SPI flash: a 960 KB app update slot, a 256 KB net-core update slot and "
         "a 6.8 MB LittleFS. The network core has its own 256 KB with MCUboot and two images.")
def flash_partitions(c):
    def part(x, y, w, h, title, sub, cls, size=16):
        c.box(x, y, w, h, [title], sub, cls=cls, size=size)

    # --- internal flash, application core ----------------------------------
    c.heading(22, 44, "Internal flash, application core — 1 MB")
    part(22, 58, 170, 96, "MCUboot", ["88 KB", "0x000000"], "box", size=15)
    part(206, 58, 732, 96, "Primary slot — application image",
         ["936 KB · starts at 0x016000", "ends with the 4 KB serial-number page at 0xFE000"],
         "hi", size=16)
    c.text(938, 174, "the serial-number page is frozen in the field; the image must stay below it",
           12, "end", "t2", italic=True)

    # --- external SPI flash -------------------------------------------------
    c.heading(22, 222, "External SPI flash — 8 MB")
    part(22, 236, 430, 90, "App update slot", ["960 KB · 0x000000", "the new app image during an update"],
         "hi", size=16)
    part(468, 236, 470, 90, "Net-core update slot", ["256 KB · 0x0F0000", "the new BLE controller image"],
         "hi", size=16)
    part(22, 340, 916, 84, "LittleFS",
         ["6960 KB · 0x130000 to 0x7FFFFF", "settings · Bluetooth bonds · serial-number mirror"],
         "soft", size=16)

    # --- internal flash, network core --------------------------------------
    c.heading(22, 462, "Internal flash, network core — 256 KB")
    y, h = 476, 60
    segs = [("MCUboot", "48 KB", 48, "0x00000", "box"), ("Image 0", "92 KB", 92, "0x0C000", "hi"),
            ("Image 1", "92 KB", 92, "0x23000", "hi"), ("Settings", "24 KB", 24, "0x3A000", "soft")]
    x = 22
    for title, size_s, n, off, cls in segs:
        w = (c.w - 44) * n / 256
        c.rect(x, y, w - 4, h, cls, rx=8)
        c.block(x + (w - 4) / 2, y + h / 2, [title, size_s], 13.5, 3, "t", True)
        c.text(x + 2, y + h + 20, off, 12, "start", "t2", mono=True)
        x += w
    c.text(c.w - 22, 440, "An update is uploaded into a secondary slot; MCUboot copies it over "
                          "the primary slot on the next boot.", 12, "end", "t2", italic=True)


@diagram("update-paths", 960, 500, "Firmware update paths",
         "Four ways in: the phone app, nRF Connect over Bluetooth, USB serial recovery from "
         "the charging base, or a programmer. The first three upload into the secondary slot; "
         "on the next reboot MCUboot verifies the signature and copies the image over the "
         "primary slot — overwrite-only, with no automatic revert.")
def update_paths(c):
    ways = [
        (60, ["SenseCraft Voice app"], ["cloud update or a local file"], "lnb"),
        (160, ["nRF Connect (phone)"], ["BLE OTA with the -ota.zip"], "lnb"),
        (260, ["USB serial recovery"], ["charging base + data cable", "nrfutil or mcumgr"], "lnb"),
    ]
    for y, title, sub, cls in ways:
        c.box(22, y, 260, 76, title, sub, size=15)
    c.box(390, 110, 240, 190, ["Secondary slot"], ["app image, 960 KB", "net-core image, 256 KB",
          "external SPI flash"], cls="soft", size=16)
    for y, _, _, cls in ways:
        c.elbow([(285, y + 38), (338, y + 38), (338, 205), (387, 205)], cls)
    c.label(338, 98, "upload", cls="t")
    for i, s in enumerate(["The running firmware stays on:", "nothing active is touched",
                           "until the whole image has arrived."]):
        c.text(22, 372 + i * 19, s, 12.5, "start", "t2", italic=True)
    c.box(390, 340, 240, 110, ["MCUboot"], ["verifies the signature", "copies over the primary slot",
          "shows the progress on the OLED"], cls="hi", size=16)
    c.link(510, 303, 510, 337, "lnb")
    c.label(500, 326, "reboot", anchor="end", cls="t")
    c.box(710, 340, 228, 110, ["New firmware"], ["runs; settings erased by an app update"],
          cls="hi", size=16)
    c.link(633, 395, 707, 395, "lnb")
    c.box(710, 110, 228, 120, ["Programmer (J-Link)"], ["full image,", "MCUboot included", "development only"],
          cls="soft", size=15)
    c.link(824, 233, 824, 337, "lnm", dash="4 5")
    c.text(812, 290, "writes the full image,", 12, "end", "t2", italic=True)
    c.text(812, 306, "no slots involved", 12, "end", "t2", italic=True)
    c.text(22, 486, "Overwrite-only: there is no test-and-confirm and no automatic revert. "
                    "A bad image is replaced by entering recovery again.", 12.5, "start", "t2", italic=True)


@diagram("power-tree", 960, 480, "Power tree",
         "The battery and USB power feed the nPM1300 power manager, which charges the battery "
         "and provides BUCK1 for the vibration motor, BUCK2 as the main 3.3 V rail, LDO1 at "
         "1.8 V for the microphones and LDO2 at 3.3 V for the SD card; four further rails are "
         "switched by GPIOs.")
def power_tree(c):
    c.box(22, 60, 180, 84, ["Li-Po battery"], ["240 mAh"], size=16)
    c.box(22, 250, 180, 84, ["USB-C"], ["via the charging base"], size=16)
    c.box(280, 150, 230, 130, ["nPM1300"], ["charger", "fuel gauge interface", "I²C1 to the MCU"],
          cls="hi", size=17)
    c.link(205, 102, 277, 180, "lnb", tail=True)
    c.link(205, 292, 277, 250, "ln", tail=True)
    rails = [
        (590, 40, ["BUCK1 — 3.3 V"], ["vibration motor"], "hi"),
        (590, 140, ["BUCK2 — 3.3 V"], ["main rail: nRF5340, nRF7002"], "hi"),
        (590, 240, ["LDO1 — 1.8 V"], ["PDM microphones"], "hi"),
        (590, 340, ["LDO2 — 3.3 V"], ["microSD card"], "hi"),
    ]
    for x, y, title, sub, cls in rails:
        c.box(x, y, 250, 76, title, sub, cls=cls, size=15)
        c.elbow([(513, 215), (552, 215), (552, y + 38), (587, y + 38)], "ln")
    c.label(552, 118, "regulators", anchor="middle", cls="t")
    c.text(590, 446, "Switched by GPIOs: oled_vdd (P1.08) · rfsw_vdd (P0.29)", 12.5, "start",
           "t2", italic=True)
    c.text(590, 464, "flash_vdd (P0.27) · PDM level shifter (P1.14)", 12.5, "start", "t2",
           italic=True)
    c.text(22, 440, "Charging stops below 0 °C and above 45 °C.", 12.5, "start", "t2", italic=True)


@diagram("python-sdk", 960, 440, "Python SDK architecture",
         "A script or a clip.* command uses ClipClient, which serialises commands onto one "
         "transport — BleTransport over bleak, or UdpTransport on the standard library. "
         "Downloads stream to a .part file, are checked with CRC32 and renamed; the live stream "
         "arrives as Opus frames through StreamReceiver, with a jitter buffer for playback.")
def python_sdk(c):
    c.box(22, 36, 280, 90, ["Your code"], ["a script, or a clip.* command"], size=17)
    c.box(370, 36, 270, 300, ["ClipClient"], ["typed, asynchronous", "one command at a time,",
          "so responses", "cannot be mixed up"], cls="hi", size=18)
    c.link(305, 81, 367, 81, "lnb", tail=True)
    c.box(710, 24, 228, 80, ["BleTransport"], ["bleak · scanning, pairing"], size=16)
    c.box(710, 124, 228, 80, ["UdpTransport"], ["standard library only"], size=16)
    c.link(643, 90, 707, 64, "lnb", tail=True)
    c.link(643, 200, 707, 164, "lnb", tail=True)
    c.box(710, 236, 228, 100, ["reSpeaker Clip"], ["the same JSON AT commands", "on every transport"],
          cls="hi", size=16)
    c.link(824, 107, 824, 121, "ln", tail=True)
    c.link(824, 207, 824, 233, "ln", tail=True)
    c.box(22, 170, 280, 90, ["download_session"], ["stream to a .part file, CRC32,", "then rename"],
          size=15)
    c.link(305, 215, 367, 215, "ln", tail=True, dash="4 5")
    c.box(22, 290, 280, 90, ["StreamReceiver · JitterBuffer"], ["the RTC live stream:", "one Opus packet per callback"],
          size=15)
    c.link(305, 335, 367, 335, "ln", tail=True, dash="4 5")
    c.text(370, 384, "The Wi-Fi transport needs nothing but Python.", 12.5, "start", "t2", italic=True)
    c.text(22, 420, "The same client works over Bluetooth and over Wi-Fi: only the transport differs.",
           12.5, "start", "t2", italic=True)


@diagram("mobile-app-architecture", 960, 460, "SenseCraft Voice app architecture",
         "The Flutter app — pages, controllers and services — stands on the SenseCraft Voice "
         "SDK, which owns the device link: BLE and the AT transport, recording sessions, "
         "Wi-Fi fast sync and OTA. The app talks to a backend over HTTPS for the account and "
         "for the speech-to-text and language-model providers.")
def mobile_app_architecture(c):
    c.box(22, 40, 520, 110, ["SenseCraft Voice app — Flutter"],
          ["pages: FILES · AI CONFIG · device", "controllers and services:", "recordings, transfers, AI configuration, OTA"],
          cls="hi", size=17)
    c.box(22, 200, 520, 110, ["SenseCraft Voice SDK"],
          ["SenseCraftVoiceClient · AtTransport · RecordingSession", "WifiFastSyncSession · OtaSession",
           "Flutter · Android · iOS — device logic only"], size=17)
    c.link(282, 153, 282, 197, "lnb", tail=True)
    c.box(22, 350, 520, 84, ["reSpeaker Clip"], ["BLE GATT · Wi-Fi UDP · mcumgr SMP over BLE"], cls="hi", size=17)
    c.link(282, 313, 282, 347, "lnb", tail=True)
    c.box(640, 110, 298, 170, ["Backend — HTTPS"], ["account and sign-in", "speech-to-text and",
          "language-model providers", "keys stored per account"], cls="soft", size=16)
    c.link(545, 95, 637, 150, "lnm", tail=True, dash="5 4")
    c.text(592, 116, "REST", 12, "middle", "t2", mono=True)
    c.text(22, 452, "The SDK is UI- and backend-agnostic: accounts, databases and AI providers "
                    "stay in the app.", 12.5, "start", "t2", italic=True)


@diagram("usb-modes", 960, 452, "What the USB connection carries",
         "Through its charging base the Clip charges whenever the cable has power. "
         "AT+USB=on brings up a CDC serial port with the same AT commands and the "
         "recording storage as a drive — the card then belongs to the computer. The "
         "bootloader's recovery mode needs none of that: it is entered with the button "
         "held while plugging in, or by the 1200-baud trigger.")
def usb_modes(c):
    c.box(22, 150, 210, 130, ["Charging base"], ["USB-C data cable", "four magnetic contacts"],
          size=16)
    c.link(235, 215, 300, 215, "lnb")
    c.box(303, 150, 213, 130, ["reSpeaker Clip"], ["USB off until asked:", "a cable alone only charges"],
          cls="hi", size=17)
    rows = [
        (22, 78, ["Charging"], ["always, whenever the cable has power"], "ln", None, "soft"),
        (116, 92, ["Serial port — CDC ACM"],
         ["with AT+USB=on: the same AT commands,", "one per line (ttyACM0, COM)"], "lnb", None, "hi"),
        (224, 100, ["Storage as a drive — MSC"],
         ["with AT+USB=on: REC/ and LOG/ on the", "computer; the device cannot read", "the card meanwhile"],
         "lnb", None, "hi"),
        (340, 78, ["Bootloader recovery"],
         ["no AT+USB=on: button held while plugging", "in, or the 1200-baud trigger"], "lnm", "4 5", "box"),
    ]
    for y, h, title, sub, cls, dash, box_cls in rows:
        c.box(600, y, 338, h, title, sub, cls=box_cls, size=15, dash=dash)
    c.elbow([(519, 180), (558, 180), (558, 61), (597, 61)], "ln")
    c.elbow([(519, 205), (558, 205), (558, 162), (597, 162)], "lnb")
    c.elbow([(519, 245), (558, 245), (558, 274), (597, 274)], "lnb")
    c.elbow([(409, 283), (409, 379), (597, 379)], "lnm", dash="4 5")
    c.text(22, 440, "AT+USB=on brings the serial port and the drive up together; unplugging the "
                    "cable — or ten minutes without one — takes them down again.", 12.5, "start",
           "t2", italic=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--only", nargs="*", default=[], help="diagram names to draw (default: all)")
    ap.add_argument("--theme", choices=["auto", "light", "dark"], default="auto",
                    help="auto keeps the media query; light/dark bake one palette in (for previews)")
    ap.add_argument("--out", default=OUT, help="output directory")
    a = ap.parse_args()
    names = a.only or list(DIAGRAMS)
    unknown = [n for n in names if n not in DIAGRAMS]
    if unknown:
        ap.error(f"unknown diagram(s): {', '.join(unknown)}; known: {', '.join(sorted(DIAGRAMS))}")
    for n in names:
        fn, w, h, title, desc = DIAGRAMS[n]
        c = Canvas(n, w, h, title, desc, a.theme)
        fn(c)
        c.save(a.out)
    print(f"{len(names)} diagram(s) written to {os.path.abspath(a.out)}")


if __name__ == "__main__":
    main()
