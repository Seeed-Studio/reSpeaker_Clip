#!/usr/bin/env python3
"""Static checks for the documentation.

    python3 docs/scripts/check_doc_links.py [--docs docs]

What it checks (all of them break either the VitePress build or the GitHub
rendering, which the build itself only partly catches):

1. Every relative / site-absolute link and image in a Markdown page of the
   documentation site resolves to a file.
2. Every ``#fragment`` link resolves to a heading of the target page, using
   the same GitHub-style ids the site generates (``github-slugger``).
3. No bare ``<placeholder>`` outside code. Markdown passes it through as an
   HTML element: the site build fails and GitHub silently swallows it.
4. Every ``docs/<page>.md`` path mentioned anywhere in the repository still
   exists (guards against pages being moved without their references).

Exit status is 1 when anything is wrong. Standard library only.
"""
import argparse
import os
import re
import subprocess
import sys
from functools import lru_cache

# Same character class as github-slugger's `regex`: control characters, ASCII
# punctuation except ``-`` and ``_``, and the listed Unicode punctuation.
SLUG_DROP = re.compile(
    r"[\x00-\x1f!-,.\/:-@\[-\^`\{-\~"
    "\\xa0\\xa1\\xa7\\xab\\xb6\\xb7\\xbb\\xbf\\xd7\\xf7"
    "\\u2010-\\u2027\\u2030-\\u203e\\u2041-\\u2052\\u2055-\\u205e"
    "\\u2190-\\u23fa\\u2500-\\u27ff\\u2900-\\u2fff\\u3000-\\u303f"
    "\\ufe10-\\ufe6f\\ufeff\\uff01-\\uff0f\\uff1a-\\uff20\\uff3b-\\uff40\\uff5b-\\uff65]"
)
EMPHASIS_UNDERSCORE = re.compile(r"(?<![A-Za-z0-9])_(?=\S)|(?<=\S)_(?![A-Za-z0-9])")
LINK = re.compile(r"\[([^\]]*)\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)")
REF_DEF = re.compile(r"^\s{0,3}\[[^\]]+\]:\s*(\S+)")
HTML_SRC = re.compile(r"<(?:img|source|a)\b[^>]*?\b(?:src|href)\s*=\s*\"([^\"]+)\"", re.I)
FRONT_LINK = re.compile(r"^\s*(?:link|src):\s*(/\S+)\s*$")
HTML_TAG = re.compile(r"<(/?)([A-Za-z][A-Za-z0-9-]*)\b[^<>]*>")
AUTOLINK = re.compile(r"<[a-z][a-z0-9+.-]*:[^<>]*>|<[^<>@]+@[^<>]+>", re.I)

# HTML elements that are legitimately written in the docs. Anything else in
# angle brackets outside code is almost certainly a placeholder.
KNOWN_TAGS = {
    "a", "abbr", "b", "blockquote", "br", "code", "details", "div", "em",
    "figcaption", "figure", "h1", "h2", "h3", "h4", "h5", "h6", "hr", "i",
    "img", "kbd", "li", "ol", "p", "path", "picture", "pre", "small", "source",
    "span", "strong", "sub", "summary", "sup", "svg", "table", "tbody", "td",
    "th", "thead", "tr", "u", "ul",
}

EXTERNAL = ("http://", "https://", "mailto:", "ftp://")


def slugify(text):
    text = text.strip().lower()
    text = SLUG_DROP.sub("", text)
    return text.replace(" ", "-")


def heading_text(raw):
    """Markdown of an ATX heading -> the text GitHub slugs."""
    text = raw.strip()
    text = re.sub(r"`+", "", text)                    # code spans keep their underscores
    text = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", text)  # links -> their text
    text = text.replace("*", "")
    text = EMPHASIS_UNDERSCORE.sub("", text)           # _emphasis_, not snake_case
    return text


def strip_code(text):
    """Remove fenced blocks, then inline code spans. Line numbers are kept."""
    out, fence = [], None
    for line in text.split("\n"):
        m = re.match(r"^\s{0,3}(`{3,}|~{3,})", line)
        if fence is None and m:
            fence = m.group(1)[0]
            out.append("")
            continue
        if fence is not None:
            if re.match(r"^\s{0,3}" + re.escape(fence) + r"{3,}\s*$", line):
                fence = None
            out.append("")
            continue
        out.append(line)
    return re.sub(r"(`+)[^\n]*?\1", lambda m: " " * len(m.group(0)), "\n".join(out))


def frontmatter_body(text):
    """Drop YAML frontmatter; return (frontmatter, body)."""
    if text.startswith("---\n"):
        end = text.find("\n---\n", 4)
        if end != -1:
            return text[4:end], text[end + 5:]
    return "", text


@lru_cache(maxsize=None)
def page(path):
    """(headings, problems) for one Markdown page."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    front, body = frontmatter_body(text)
    bare = strip_code(body)
    seen, slugs = {}, set()
    lines = bare.split("\n")

    def add(heading):
        s = slugify(heading)
        n = seen.get(s, 0)
        seen[s] = n + 1
        slugs.add(s if n == 0 else f"{s}-{n}")

    for i, line in enumerate(lines):
        m = re.match(r"^\s{0,3}#{1,6}\s+(.*?)\s*#*\s*$", line)
        if m:
            add(heading_text(m.group(1)))
            continue
        nxt = lines[i + 1] if i + 1 < len(lines) else ""
        # Setext heading: a text line underlined with === or ---.
        if (line.strip() and not line.startswith(("    ", "\t", "|", ">", "#"))
                and re.fullmatch(r"\s{0,3}(=+|-+)", nxt)):
            add(heading_text(line))
    problems = []
    for no, line in enumerate(bare.split("\n"), 1):
        scan = AUTOLINK.sub(lambda m: " " * len(m.group(0)), line)
        scan = HTML_TAG.sub(lambda m: " " * len(m.group(0)) if m.group(2).lower() in KNOWN_TAGS else m.group(0), scan)
        for tag in re.findall(r"</?[A-Za-z][^<>]*>", scan):
            problems.append((no, f"bare <...> in prose (put it in backticks): {tag[:60]}"))
    return slugs, problems


def resolve(docs, src, target):
    """Link target -> (site-absolute or None, path, fragment)."""
    target = target.split(" ")[0]
    if target.startswith(EXTERNAL):
        return False, None, None
    path, _, fragment = target.partition("#")
    path = path.split("?")[0]
    if path == "":
        return False, src, fragment
    if path.startswith("/"):
        return True, os.path.join(docs, path.lstrip("/")), fragment
    return False, os.path.normpath(os.path.join(os.path.dirname(src), path)), fragment


def candidate_paths(docs, site_absolute, path):
    """The files a link can refer to: the page itself, the page with .md or an
    index.md, or — for a site-absolute path — an asset in docs/public."""
    out = [path]
    if not os.path.splitext(path)[1]:
        out += [path + ".md", os.path.join(path, "index.md")]
    elif path.endswith(".html"):
        out += [path[:-5] + ".md"]
    if site_absolute:
        out += [os.path.join(docs, "public", os.path.relpath(path, docs))]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--docs", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    args = ap.parse_args()
    docs = os.path.abspath(args.docs)
    repo = os.path.abspath(os.path.join(docs, ".."))
    problems = []

    pages = []
    for root, dirs, files in os.walk(docs):
        dirs[:] = [d for d in dirs if not d.startswith(".") and d != "node_modules"]
        for f in files:
            if f.endswith(".md"):
                pages.append(os.path.join(root, f))

    for src in sorted(pages):
        with open(src, encoding="utf-8") as f:
            text = f.read()
        front, body = frontmatter_body(text)
        bare = strip_code(body)
        rel = os.path.relpath(src, docs)
        for _, msg in page(src)[1]:
            problems.append(f"{rel}: {msg}")

        targets = []  # (line, target)
        for no, line in enumerate(bare.split("\n"), 1):
            targets += [(no, m.group(2)) for m in LINK.finditer(line)]
            targets += [(no, m.group(1)) for m in HTML_SRC.finditer(line)]
            m = REF_DEF.match(line)
            if m:
                targets.append((no, m.group(1)))
        offset = 0 if not front else front.count("\n") + 2
        for no, target in targets:
            site_absolute, path, fragment = resolve(docs, src, target)
            if path is None:
                continue
            candidates = candidate_paths(docs, site_absolute, path)
            if not any(os.path.isfile(p) for p in candidates):
                problems.append(f"{rel}:{no + offset}: dead link {target}")
                continue
            if fragment and path.endswith(".md"):
                real = next(p for p in candidates if os.path.isfile(p))
                if fragment not in page(real)[0]:
                    problems.append(f"{rel}:{no + offset}: broken anchor {target}")
        for no, line in enumerate(front.split("\n"), 1):
            m = FRONT_LINK.match(line)
            if m:
                site_absolute, path, _ = resolve(docs, src, m.group(1))
                if path and not any(os.path.isfile(p) for p in candidate_paths(docs, site_absolute, path)):
                    problems.append(f"{rel}: frontmatter: dead link {m.group(1)}")

    # References to documentation pages from the rest of the repository.
    # Outside a git checkout (a scratch directory) only the pages are checked.
    git = subprocess.run(["git", "ls-files"], cwd=repo, capture_output=True, text=True)
    tracked = git.stdout.splitlines() if git.returncode == 0 else []
    doc_ref = re.compile(r"(?<![\w/])docs/[\w./-]+\.md")
    for path in tracked:
        if path.endswith((".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg", ".pdf", ".ico", ".zip", ".bin", ".hex", ".stp", ".docx")):
            continue
        full = os.path.join(repo, path)
        if not os.path.isfile(full):
            continue
        try:
            text = open(full, encoding="utf-8").read()
        except (UnicodeDecodeError, ValueError):
            continue
        for no, line in enumerate(text.split("\n"), 1):
            if "py_test/" in line or path.startswith(("docs/", "release_notes/")):
                continue
            for ref in doc_ref.findall(line):
                if any(c in ref for c in "X*<>{}"):
                    continue  # a pattern, e.g. docs/release_notes/vX.Y.Z.md
                # A sub-project may mean its own docs/ directory (mobile/app/docs,
                # sdk/docs, applications/clip/tests/docs): try every ancestor.
                parts = path.split("/")
                bases = [repo] + [os.path.join(repo, *parts[:k]) for k in range(1, len(parts))]
                if not any(os.path.isfile(os.path.normpath(os.path.join(b, ref))) for b in bases):
                    problems.append(f"{path}:{no}: stale reference {ref}")

    if problems:
        print("\n".join(problems))
        print(f"{len(problems)} problem(s)")
        return 1
    print(f"OK: {len(pages)} pages checked, links / anchors / placeholders / page references are consistent")
    return 0


if __name__ == "__main__":
    sys.exit(main())
