#!/usr/bin/env python3
"""Export iLand Quarto documentation into NotebookLM bundles and llms.txt files.

Reads `_quarto.yml` for canonical page ordering, discovers all active `.qmd`
pages across `docs/`, converts Quarto-specific syntax (YAML frontmatter,
Setext headings, callouts/fenced divs, raw HTML blocks, relative `.qmd` links,
and BITE Zoo `file="..."` JavaScript includes) into clean Markdown, and writes:

  - Eight thematic Markdown bundles (`01-*.md` .. `08-*.md`) sized well within
    Google NotebookLM's 500,000-word per-source limit.
  - `llms.txt` (compact Markdown documentation index per llmstxt.org).
  - `llms-full.txt` (concatenated technical documentation, Bundles 01-07 by default).

Usage:
    python3 docs/export_llm_docs.py -o /path/to/output_dir
"""

from __future__ import annotations

import argparse
import datetime as dt
import os
import posixpath
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import yaml

# Navigation, redirect, or legacy stub pages that add noise without unique content.
EXCLUDED_FILES: set[str] = {
    "index.qmd",
    "hub.qmd",
    "wiki/startpage.qmd",
    "wiki/index.qmd",
    "wiki/reference.qmd",
    "wiki/iland-hub.qmd",
    "wiki/iland-model-documentation.qmd",
    "wiki/downloadold.qmd",
    "wiki/download-statistics.qmd",
    "wiki/how-to.qmd",
    "blog/index.qmd",
}

# Explicit bundle assignments for unlisted wiki/root/bite files so every page
# lands in the most thematically appropriate NotebookLM source.
UNLISTED_OVERRIDES: dict[str, str] = {
    # 01: Overview & Physiology
    "wiki/abstract.qmd": "01",
    "wiki/project-abstract.qmd": "01",
    "wiki/model-design.qmd": "01",
    "wiki/technical-design.qmd": "01",
    "wiki/development-strategy.qmd": "01",
    "wiki/resource-units.qmd": "01",
    "wiki/simulation-sequence.qmd": "01",
    "wiki/iland-water-cycle-issue-2019.qmd": "01",
    "wiki/evaluation-of-light-competition.qmd": "01",
    "wiki/lighttests.qmd": "01",
    # 02: Demographics & Submodules
    "wiki/dead-trees.qmd": "02",
    "wiki/snag-dynamics.qmd": "02",
    "wiki/development-stages.qmd": "02",
    # 03: Disturbances & BITE
    "bite/codeexamples.qmd": "03",
    "bite/zoo/index.qmd": "03",
    # 04: Forest Management & ABE
    "wiki/abe-example-setting-target-species-composition.qmd": "04",
    "wiki/management-example-hja-fire-history.qmd": "04",
    "wiki/management-example-restoration-area-modern-javascript.qmd": "04",
    "wiki/object-management.qmd": "04",
    # 05: Working with iLand
    "download.qmd": "05",
    "wiki/climatedata.qmd": "05",
    "wiki/filenames-and-paths.qmd": "05",
    "wiki/object-climateconverter.qmd": "05",
    "wiki/software-getting-started.qmd": "05",
    "wiki/sourcecode.qmd": "05",
    "wiki/iland-software-and-source-code.qmd": "05",
    "wiki/open-source.qmd": "05",
    "wiki/qt.qmd": "05",
    "wiki/iland-releases.qmd": "05",
    "wiki/iland-previous-releases.qmd": "05",
    # 08: Publications & Blog
    "iland-publications.qmd": "08",
}

BUNDLE_SPECS: list[tuple[str, str, str]] = [
    (
        "01",
        "01-about-and-physiology.md",
        "iLand Documentation — Part 1A: Overview & Physiological Processes",
    ),
    (
        "02",
        "02-demographics-and-submodules.md",
        "iLand Documentation — Part 1B: Demographic Processes & Submodules",
    ),
    (
        "03",
        "03-disturbances-and-bite.md",
        "iLand Documentation — Part 1C: Disturbances & BITE Module",
    ),
    (
        "04",
        "04-forest-management-abe.md",
        "iLand Documentation — Part 1D: Forest Management & ABE",
    ),
    (
        "05",
        "05-working-with-iland.md",
        "iLand Documentation — Part 2: Working with iLand (Software, Landscape Setup & Scripting)",
    ),
    (
        "06",
        "06-reference-settings-outputs.md",
        "iLand Documentation — Part 3: Reference (Project Settings, Outputs, Species Parameters & Variables)",
    ),
    (
        "07",
        "07-javascript-api.md",
        "iLand Documentation — JavaScript API Reference (Core, ABE & ABE Library)",
    ),
    (
        "08",
        "08-publications-and-blog.md",
        "iLand Publications, News & Development Blog",
    ),
]

FENCE_OPEN_RE = re.compile(r"^(`{3,}|~{3,})(.*)$")
FILE_ATTR_RE = re.compile(r"""\bfile\s*=\s*(?:"([^"]+)"|'([^']+)'|([^\s}]+))""")
CALLOUT_TYPE_RE = re.compile(r"\bcallout-([a-zA-Z0-9_-]+)")
TITLE_ATTR_RE = re.compile(r"""\btitle\s*=\s*(?:"([^"]*)"|'([^']*)')""")
FENCED_DIV_RE = re.compile(r"^:{3,}(.*)$")
ATX_HEADING_RE = re.compile(r"^(#{1,6})(\s+.*)$")
SETEXT_UNDERLINE_RE = re.compile(r"^(=+|-+)\s*$")
MD_LINK_RE = re.compile(r"(?<!!)\[([^\]]+)\]\(([^)]+)\)")
IMG_ATTR_RE = re.compile(r"(!\[[^\]]*\]\([^)]+\))\{[^}]*\}")
HTML_IMG_RE = re.compile(r"<img\b([^>]*)>", re.IGNORECASE)
ALT_ATTR_RE = re.compile(r"""\balt\s*=\s*(?:"([^"]*)"|'([^']*)')""", re.IGNORECASE)

GENERIC_IMAGE_ALTS = {"image", "img", "icon", "picture", "photo", ""}


@dataclass
class PageEntry:
    rel_path: str
    section: str


@dataclass
class RenderedPage:
    rel_path: str
    section: str
    title: str
    url: str
    subtitle: str = ""
    description: str = ""
    date: str = ""
    markdown: str = ""
    word_count: int = 0
    inlined_js: int = 0


@dataclass
class BundleData:
    key: str
    filename: str
    title: str
    pages: list[RenderedPage] = field(default_factory=list)
    markdown: str = ""
    word_count: int = 0


def prettify_slug(rel_path: str) -> str:
    """Create a readable title fallback from a relative `.qmd` path."""
    p = Path(rel_path)
    stem = p.parent.name if p.stem == "index" and p.parent.name else p.stem
    return stem.replace("-", " ").replace("_", " ").strip().title() or rel_path


def is_hidden_or_underscore(rel_path: str) -> bool:
    """Return True if any path segment starts with `.` or `_`."""
    return any(part.startswith((".", "_")) for part in Path(rel_path).parts)


def discover_qmd_files(docs_dir: Path) -> set[str]:
    """Discover all non-hidden, non-underscore `.qmd` files under `docs_dir`."""
    found: set[str] = set()
    for dirpath, dirnames, filenames in os.walk(docs_dir):
        dirnames[:] = sorted(
            d for d in dirnames if not d.startswith((".", "_"))
        )
        for fn in sorted(filenames):
            if not fn.endswith(".qmd") or fn.startswith((".", "_")):
                continue
            rel = Path(dirpath, fn).relative_to(docs_dir).as_posix()
            if not is_hidden_or_underscore(rel):
                found.add(rel)
    return found


def walk_sidebar_contents(
    items: list[Any], trail: tuple[str, ...] = ()
) -> list[tuple[str, str]]:
    """Flatten Quarto sidebar `contents` into `(rel_path, section_breadcrumb)` pairs."""
    result: list[tuple[str, str]] = []
    for item in items:
        if isinstance(item, str):
            result.append((item.lstrip("/"), " > ".join(trail)))
        elif isinstance(item, dict):
            sec_name = item.get("section")
            next_trail = (*trail, str(sec_name)) if sec_name else trail
            if "file" in item and isinstance(item["file"], str):
                result.append((item["file"].lstrip("/"), " > ".join(next_trail)))
            if "href" in item and isinstance(item["href"], str):
                href = item["href"].lstrip("/")
                if href.endswith(".qmd"):
                    result.append((href, " > ".join(next_trail)))
            if "contents" in item and isinstance(item["contents"], list):
                result.extend(walk_sidebar_contents(item["contents"], next_trail))
    return result


def parse_frontmatter(raw: str, rel_path: str) -> tuple[dict[str, Any], str]:
    """Split leading YAML frontmatter from body text and normalize fields."""
    text = raw.lstrip("\ufeff").replace("\r\n", "\n").replace("\r", "\n")
    m = re.match(r"^---\s*\n(.*?)\n---(?:\s*\n|$)", text, re.DOTALL)
    if not m:
        return {"title": prettify_slug(rel_path)}, text

    yaml_block = m.group(1)
    body = text[m.end() :]
    meta: dict[str, Any] = {}
    try:
        loaded = yaml.safe_load(yaml_block)
        if isinstance(loaded, dict):
            meta = loaded
    except yaml.YAMLError:
        title_m = re.search(
            r"""^(?:title|pagetitle)\s*:\s*(?:"([^"]+)"|'([^']+)'|(.+))$""",
            yaml_block,
            re.MULTILINE,
        )
        if title_m:
            meta["title"] = next(g for g in title_m.groups() if g is not None).strip()

    if not meta.get("title"):
        meta["title"] = meta.get("pagetitle") or prettify_slug(rel_path)

    for key, val in list(meta.items()):
        if isinstance(val, (dt.date, dt.datetime)):
            meta[key] = val.isoformat()

    return meta, body


def _is_closing_fence(line: str, fence_char: str, fence_len: int) -> bool:
    stripped = line.strip()
    if not stripped:
        return False
    return (
        len(stripped) >= fence_len
        and set(stripped) == {fence_char}
    )


def _split_inline_code_and_apply(text: str, transform) -> str:
    """Apply `transform` only to segments outside inline backtick code spans."""
    parts: list[str] = []
    pos = 0
    n = len(text)
    while pos < n:
        tick_start = text.find("`", pos)
        if tick_start == -1:
            parts.append(transform(text[pos:]))
            break
        tick_end = tick_start
        while tick_end < n and text[tick_end] == "`":
            tick_end += 1
        delim = text[tick_start:tick_end]

        search_from = tick_end
        close_idx = -1
        while search_from < n:
            cand = text.find(delim, search_from)
            if cand == -1:
                break
            after = cand + len(delim)
            # Match exact backtick run length (neither preceded nor followed by `)
            if (cand == 0 or text[cand - 1] != "`") and (after == n or text[after] != "`"):
                close_idx = cand
                break
            search_from = cand + 1

        if close_idx == -1:
            # Unmatched backtick run: treat opening ticks literally and continue
            parts.append(transform(text[pos:tick_end]))
            pos = tick_end
        else:
            if tick_start > pos:
                parts.append(transform(text[pos:tick_start]))
            end_pos = close_idx + len(delim)
            parts.append(text[tick_start:end_pos])
            pos = end_pos
    return "".join(parts)


def _ext_to_lang(filename: str) -> str:
    ext = Path(filename).suffix.lower().lstrip(".")
    return {"js": "javascript", "py": "python", "sh": "bash", "r": "r"}.get(ext, ext)


def _expand_fences_and_strip_html(
    lines: list[str], qmd_file: Path
) -> tuple[list[str], int]:
    """Expand BITE Zoo `file="..."` blocks and drop raw `{=html}` fenced blocks."""
    out: list[str] = []
    inlined_js = 0
    i = 0
    n = len(lines)

    while i < n:
        line = lines[i]
        m = FENCE_OPEN_RE.match(line)
        if not m:
            out.append(line)
            i += 1
            continue

        fence_seq, info = m.group(1), m.group(2).strip()
        fence_char, fence_len = fence_seq[0], len(fence_seq)

        # Find matching closing fence
        j = i + 1
        while j < n and not _is_closing_fence(lines[j], fence_char, fence_len):
            j += 1

        inner_lines = lines[i + 1 : j]
        closing_line = lines[j] if j < n else fence_seq

        if info == "{=html}":
            # Drop raw HTML blocks completely
            i = j + 1 if j < n else n
            continue

        file_m = FILE_ATTR_RE.search(info)
        if file_m and not any(ln.strip() for ln in inner_lines):
            fname = next(g for g in file_m.groups() if g is not None)
            target_path = qmd_file.parent / fname
            if target_path.is_file():
                code = (
                    target_path.read_text(encoding="utf-8", errors="replace")
                    .lstrip("\ufeff")
                    .replace("\r\n", "\n")
                    .replace("\r", "\n")
                    .rstrip("\n")
                )
                lang = _ext_to_lang(fname)
                lang_m = re.search(r"^\{\s*\.([a-zA-Z0-9_-]+)", info)
                if lang_m:
                    lang = lang_m.group(1)
                out.append(f"**Source file:** `{fname}`")
                out.append("")
                out.append(f"{fence_seq}{lang}")
                out.extend(code.split("\n"))
                out.append(closing_line)
                inlined_js += 1
            else:
                print(
                    f"Warning: referenced source file not found: {target_path}",
                    file=sys.stderr,
                )
                out.append(f"*(Missing referenced source file: `{fname}`)*")
            i = j + 1 if j < n else n
            continue

        # Regular code block: preserve verbatim (also strip Quarto `{.lang}` brace wrapper if simple)
        if j >= n and not any(ln.strip() for ln in inner_lines):
            # Drop dangling empty fence at EOF so it cannot bleed into subsequent pages
            i = n
            continue

        simple_brace = re.fullmatch(r"\{\s*\.([a-zA-Z0-9_-]+)\s*\}", info)
        if simple_brace:
            out.append(f"{fence_seq}{simple_brace.group(1)}")
        else:
            out.append(line)
        out.extend(inner_lines)
        out.append(closing_line)
        i = j + 1 if j < n else n

    return out, inlined_js


def _strip_html_outside_fences(text: str) -> str:
    """Remove `<script>`, `<style>`, and HTML comments outside fenced code blocks."""
    out_chunks: list[str] = []
    lines = text.split("\n")
    buf: list[str] = []
    in_fence = False
    fence_char = ""
    fence_len = 0

    def flush_prose() -> None:
        if not buf:
            return
        chunk = "\n".join(buf)
        buf.clear()

        def clean_prose(seg: str) -> str:
            seg = re.sub(
                r"<script\b[^>]*>.*?</script>", "", seg, flags=re.IGNORECASE | re.DOTALL
            )
            seg = re.sub(
                r"<style\b[^>]*>.*?</style>", "", seg, flags=re.IGNORECASE | re.DOTALL
            )
            seg = re.sub(r"<!--.*?-->", "", seg, flags=re.DOTALL)
            return seg

        out_chunks.append(_split_inline_code_and_apply(chunk, clean_prose))

    for line in lines:
        if not in_fence:
            m = FENCE_OPEN_RE.match(line)
            if m:
                flush_prose()
                in_fence = True
                fence_char, fence_len = m.group(1)[0], len(m.group(1))
                out_chunks.append(line)
            else:
                buf.append(line)
        else:
            out_chunks.append(line)
            if _is_closing_fence(line, fence_char, fence_len):
                in_fence = False

    flush_prose()
    return "\n".join(out_chunks)


def _is_plain_setext_candidate(prev_line: str) -> bool:
    s = prev_line.strip()
    if not s:
        return False
    if s[0] in ("#", "-", "*", "+", ">", "|", ":", "`", "~"):
        return False
    if re.match(r"^\d+[.)]\s", s):
        return False
    if SETEXT_UNDERLINE_RE.match(s):
        return False
    return True


def _rewrite_link_target(target: str, rel_dir: str, site_url: str) -> str:
    """Convert relative `.qmd` links into canonical live `.html` URLs."""
    raw = target.strip()
    title_suffix = ""
    title_m = re.match(r"""^(\S+)(\s+(?:"[^"]*"|'[^']*'))$""", raw)
    if title_m:
        raw, title_suffix = title_m.group(1), title_m.group(2)

    if raw.startswith(("http://", "https://", "mailto:", "ftp://", "#")):
        return target

    path_part, sep, anchor = raw.partition("#")
    if not path_part.lower().endswith(".qmd"):
        return target

    if path_part.startswith("/"):
        norm_rel = posixpath.normpath(path_part.lstrip("/"))
    else:
        base = "" if rel_dir in ("", ".") else rel_dir
        norm_rel = posixpath.normpath(posixpath.join(base, path_part))

    if norm_rel.startswith("../"):
        return target

    html_rel = re.sub(r"\.qmd$", ".html", norm_rel, flags=re.IGNORECASE)
    full_url = f"{site_url}/{html_rel}"
    if sep:
        full_url = f"{full_url}#{anchor}"
    return f"{full_url}{title_suffix}"


def _clean_html_img(match: re.Match[str]) -> str:
    attrs = match.group(1)
    alt_m = ALT_ATTR_RE.search(attrs)
    if alt_m:
        alt = next(g for g in alt_m.groups() if g is not None).strip()
        if alt.lower() not in GENERIC_IMAGE_ALTS:
            return f"*[Image: {alt}]*"
    return ""


def _transform_prose_lines(
    lines: list[str], rel_dir: str, site_url: str
) -> list[str]:
    """Normalize divs, Setext/ATX headings, links, and image tags outside code fences."""
    out: list[str] = []
    in_fence = False
    fence_char = ""
    fence_len = 0

    # Pass 1: fenced divs and Setext headings -> ATX headings
    pass1: list[str] = []
    for line in lines:
        if not in_fence:
            fm = FENCE_OPEN_RE.match(line)
            if fm:
                in_fence = True
                fence_char, fence_len = fm.group(1)[0], len(fm.group(1))
                pass1.append(line)
                continue

            # Quarto fenced divs
            div_m = FENCED_DIV_RE.match(line.strip())
            if div_m:
                attrs = div_m.group(1)
                cm = CALLOUT_TYPE_RE.search(attrs)
                if cm:
                    ctype = cm.group(1).replace("-", " ").title()
                    tm = TITLE_ATTR_RE.search(attrs)
                    ctitle = (
                        next(g for g in tm.groups() if g is not None).strip()
                        if tm
                        else ""
                    )
                    label = f"**{ctype} — {ctitle}:**" if ctitle else f"**{ctype}:**"
                    pass1.append(label)
                    pass1.append("")
                # Non-callout fenced div open/close lines are dropped
                continue

            # Setext headings
            um = SETEXT_UNDERLINE_RE.match(line.strip())
            if um and len(um.group(1)) >= 3 and pass1 and _is_plain_setext_candidate(pass1[-1]):
                title_text = pass1.pop().strip()
                prefix = "#" if um.group(1)[0] == "=" else "##"
                pass1.append(f"{prefix} {title_text}")
                continue

            pass1.append(line)
        else:
            pass1.append(line)
            if _is_closing_fence(line, fence_char, fence_len):
                in_fence = False

    # Pass 2: demote ATX headings by 1 level and rewrite links/images outside fences
    in_fence = False
    for line in pass1:
        if not in_fence:
            fm = FENCE_OPEN_RE.match(line)
            if fm:
                in_fence = True
                fence_char, fence_len = fm.group(1)[0], len(fm.group(1))
                out.append(line)
                continue

            hm = ATX_HEADING_RE.match(line)
            if hm:
                hashes, rest = hm.group(1), hm.group(2)
                new_level = min(len(hashes) + 1, 6)
                line = f"{'#' * new_level}{rest}"

            def rewrite_prose(seg: str) -> str:
                seg = IMG_ATTR_RE.sub(r"\1", seg)
                seg = HTML_IMG_RE.sub(_clean_html_img, seg)
                seg = MD_LINK_RE.sub(
                    lambda m: f"[{m.group(1)}]({_rewrite_link_target(m.group(2), rel_dir, site_url)})",
                    seg,
                )
                return seg

            line = _split_inline_code_and_apply(line, rewrite_prose)
            out.append(line)
        else:
            out.append(line)
            if _is_closing_fence(line, fence_char, fence_len):
                in_fence = False

    return out


def _collapse_blank_lines(text: str) -> str:
    """Collapse 3+ consecutive blank lines outside fenced code blocks to 2 newlines."""
    lines = text.split("\n")
    out: list[str] = []
    in_fence = False
    fence_char = ""
    fence_len = 0
    blank_run = 0

    for line in lines:
        if not in_fence:
            fm = FENCE_OPEN_RE.match(line)
            if fm:
                blank_run = 0
                in_fence = True
                fence_char, fence_len = fm.group(1)[0], len(fm.group(1))
                out.append(line)
                continue
            if line.strip() == "":
                blank_run += 1
                if blank_run <= 2:
                    out.append("")
            else:
                blank_run = 0
                out.append(line.rstrip())
        else:
            out.append(line)
            if _is_closing_fence(line, fence_char, fence_len):
                in_fence = False

    return "\n".join(out).strip()


def render_page(
    entry: PageEntry, docs_dir: Path, site_url: str
) -> RenderedPage:
    """Read, clean, and format a single `.qmd` page for LLM/NotebookLM ingestion."""
    qmd_path = docs_dir / entry.rel_path
    raw = qmd_path.read_text(encoding="utf-8", errors="replace")
    meta, body = parse_frontmatter(raw, entry.rel_path)

    rel_dir = posixpath.dirname(entry.rel_path)
    rel_html = re.sub(r"\.qmd$", ".html", entry.rel_path, flags=re.IGNORECASE)
    url = f"{site_url}/{rel_html}"

    body_lines = body.split("\n")
    body_lines, inlined_js = _expand_fences_and_strip_html(body_lines, qmd_path)
    body_text = _strip_html_outside_fences("\n".join(body_lines))
    cleaned_lines = _transform_prose_lines(body_text.split("\n"), rel_dir, site_url)
    cleaned_body = _collapse_blank_lines("\n".join(cleaned_lines))

    title = str(meta.get("title", "")).strip() or prettify_slug(entry.rel_path)
    subtitle = str(meta.get("subtitle", "")).strip()
    description = str(meta.get("description", "")).strip()
    date_str = str(meta.get("date", "")).strip()

    meta_lines = [
        f"- **Source URL:** {url}",
        f"- **Section:** {entry.section}",
    ]
    if subtitle:
        meta_lines.append(f"- **Subtitle:** {subtitle}")
    if description:
        meta_lines.append(f"- **Description:** {description}")
    if meta.get("author"):
        meta_lines.append(f"- **Author:** {meta['author']}")
    if date_str:
        meta_lines.append(f"- **Date:** {date_str}")
    if meta.get("host"):
        meta_lines.append(f"- **Host:** {meta['host']}")
    if meta.get("cell-size"):
        meta_lines.append(f"- **Cell size:** {meta['cell-size']}")
    if meta.get("paper-doi"):
        doi = str(meta["paper-doi"]).strip()
        doi_val = doi if doi.startswith("http") else f"https://doi.org/{doi}"
        meta_lines.append(f"- **DOI:** {doi_val}")
    if meta.get("categories"):
        cats = meta["categories"]
        cat_str = ", ".join(str(c) for c in cats) if isinstance(cats, list) else str(cats)
        if cat_str.strip():
            meta_lines.append(f"- **Categories:** {cat_str}")

    header = f"# {title}\n\n" + "\n".join(meta_lines)
    full_md = f"{header}\n\n{cleaned_body}" if cleaned_body else header
    words = len(full_md.split())

    return RenderedPage(
        rel_path=entry.rel_path,
        section=entry.section,
        title=title,
        url=url,
        subtitle=subtitle,
        description=description,
        date=date_str,
        markdown=full_md,
        word_count=words,
        inlined_js=inlined_js,
    )


def _auto_route_unlisted(rel_path: str) -> str:
    """Heuristically assign any newly added unlisted `.qmd` file to a bundle."""
    low = rel_path.lower()
    if low.startswith("bite/"):
        return "03"
    if low.startswith("apidoc/"):
        return "07"
    if low.startswith("blog/"):
        return "08"
    if low.startswith(("wiki/abe-", "wiki/management-")):
        return "04"
    if any(tok in low for tok in ("fire", "wind", "bark", "bite", "disturbance")):
        return "03"
    return "05"


def collect_bundle_entries(
    docs_dir: Path, cfg: dict[str, Any]
) -> dict[str, list[PageEntry]]:
    """Build ordered, deduplicated `PageEntry` lists for Bundles `01`..`08`."""
    all_qmds = discover_qmd_files(docs_dir)
    sidebars = {
        sb["id"]: sb
        for sb in cfg.get("website", {}).get("sidebar", [])
        if isinstance(sb, dict) and "id" in sb
    }

    assigned: dict[str, list[PageEntry]] = {k: [] for k, _, _ in BUNDLE_SPECS}
    seen: set[str] = set()

    def add(bundle_key: str, rel_path: str, section: str) -> None:
        rel = rel_path.lstrip("/")
        if rel in EXCLUDED_FILES or rel in seen or rel not in all_qmds:
            return
        seen.add(rel)
        assigned[bundle_key].append(PageEntry(rel_path=rel, section=section))

    # --- 1. Parse `wiki` sidebar ---
    wiki_sb = sidebars.get("wiki", {})
    for item in wiki_sb.get("contents", []):
        if not isinstance(item, dict):
            continue
        part_name = str(item.get("section", ""))

        if part_name == "Part 1: Model Documentation":
            for sub in item.get("contents", []):
                if not isinstance(sub, dict):
                    continue
                sub_name = str(sub.get("section", ""))
                pairs = walk_sidebar_contents([sub], ("Part 1: Model Documentation",))
                if sub_name in ("About iLand", "Physiological Processes"):
                    target = "01"
                elif sub_name in ("Demographic Processes", "Submodules"):
                    target = "02"
                elif sub_name == "Disturbances":
                    target = "03"
                elif sub_name == "Forest Management":
                    target = "04"
                else:
                    target = "01"
                for rel, sec in pairs:
                    add(target, rel, sec)

        elif part_name == "Part 2: Working with iLand":
            for rel, sec in walk_sidebar_contents([item]):
                if rel == "wiki/expression.qmd":
                    # Reserved for Bundle 06 Reference
                    continue
                add("05", rel, sec)

        elif part_name == "Part 3: Reference & Resources":
            for rel, sec in walk_sidebar_contents([item]):
                if rel == "iland-publications.qmd":
                    # Reserved for Bundle 08 Publications & Blog
                    continue
                add("06", rel, sec)

    # --- 2. Parse `bite` sidebar + BITE Zoo agents ---
    bite_sb = sidebars.get("bite", {})
    for rel, sec in walk_sidebar_contents(
        bite_sb.get("contents", []), ("BITE Module",)
    ):
        add("03", rel, sec)
    add("03", "bite/codeexamples.qmd", "BITE Module > Examples")
    add("03", "bite/zoo/index.qmd", "BITE Module > BITE Zoo")
    for rel in sorted(all_qmds):
        if rel.startswith("bite/zoo/") and rel != "bite/zoo/index.qmd":
            add("03", rel, "BITE Module > BITE Zoo")

    # --- 3. Parse `apidoc` sidebar (with section overview pages) ---
    apidoc_classes_dir = docs_dir / "apidoc" / "classes"
    if not apidoc_classes_dir.is_dir() or not any(apidoc_classes_dir.rglob("*.qmd")):
        print(
            "Warning: `docs/apidoc/classes/` has no `.qmd` files. "
            "Run `python3 docs/apidoc/generate.py` first to include the JavaScript API docs.",
            file=sys.stderr,
        )

    apidoc_sb = sidebars.get("apidoc", {})
    for item in apidoc_sb.get("contents", []):
        if isinstance(item, str):
            add("07", item, "JavaScript API")
        elif isinstance(item, dict):
            sec_name = str(item.get("section", ""))
            if sec_name == "iLand Core API":
                add(
                    "07",
                    "apidoc/classes/iland/iland.qmd",
                    "JavaScript API > iLand Core API",
                )
            elif sec_name == "Agent-Based Management (ABE) API":
                add(
                    "07",
                    "apidoc/classes/abe/abe.qmd",
                    "JavaScript API > Agent-Based Management (ABE) API",
                )
            for rel, sec in walk_sidebar_contents([item], ("JavaScript API",)):
                add("07", rel, sec)

    # --- 4. Explicit overrides for unlisted files ---
    for rel, bundle_key in UNLISTED_OVERRIDES.items():
        if rel == "iland-publications.qmd":
            add(bundle_key, rel, "Publications")
        elif rel == "download.qmd":
            add(bundle_key, rel, "Working with iLand > Download")
        elif rel.startswith("wiki/"):
            add(bundle_key, rel, "Wiki (Additional Reference)")
        else:
            add(bundle_key, rel, "Documentation")

    # --- 5. Blog posts sorted newest-first by YAML `date` ---
    blog_items: list[tuple[str, str]] = []
    for rel in sorted(all_qmds):
        if rel.startswith("blog/") and rel not in EXCLUDED_FILES and rel not in seen:
            raw = (docs_dir / rel).read_text(encoding="utf-8", errors="replace")
            meta, _ = parse_frontmatter(raw, rel)
            date_str = str(meta.get("date", "")).strip()
            blog_items.append((date_str, rel))
    blog_items.sort(key=lambda pair: (pair[0], pair[1]), reverse=True)
    for _, rel in blog_items:
        add("08", rel, "News & Blog")

    # --- 6. Catch-all for any remaining unlisted files ---
    remaining = sorted(all_qmds - EXCLUDED_FILES - seen)
    for rel in remaining:
        bundle_key = _auto_route_unlisted(rel)
        print(f"Info: auto-routed unlisted page `{rel}` -> bundle {bundle_key}")
        add(bundle_key, rel, "Additional Documentation")

    return assigned


def build_bundle_markdown(
    spec: tuple[str, str, str],
    pages: list[RenderedPage],
    site_url: str,
    export_date: str,
) -> BundleData:
    """Assemble a thematic Markdown bundle with summary header, TOC, and pages."""
    key, filename, title = spec
    content_words = sum(p.word_count for p in pages)

    toc_lines = [
        f"{idx}. [{p.title}]({p.url}) — *{p.section}*"
        for idx, p in enumerate(pages, start=1)
    ]

    header = "\n".join(
        [
            f"# {title}",
            "",
            f"> Exported from the official iLand documentation ({site_url}) on {export_date}.",
            f"> Contains {len(pages)} pages (~{content_words:,} words).",
            "",
            "## Contents",
            "",
            *toc_lines,
        ]
    )

    sections = [header] + [f"---\n\n{p.markdown}" for p in pages]
    full_text = "\n\n".join(sections) + "\n"

    return BundleData(
        key=key,
        filename=filename,
        title=title,
        pages=pages,
        markdown=full_text,
        word_count=len(full_text.split()),
    )


def build_llms_txt(
    bundles: list[BundleData], site_url: str, export_date: str
) -> str:
    """Generate an `llms.txt` index file following the llmstxt.org specification."""
    lines = [
        "# iLand — Individual-based Forest Landscape and Disturbance Model",
        "",
        (
            f"> Official technical documentation, user guides, XML project settings, "
            f"output schemas, BITE biotic disturbance modules, and JavaScript scripting APIs "
            f"for the iLand forest landscape simulation model ({site_url})."
        ),
        "",
        f"Exported on {export_date}. Complete single-file technical documentation: [{site_url}/llms-full.txt]({site_url}/llms-full.txt)",
        "",
    ]

    for bundle in bundles:
        heading = "Optional: Publications, News & Development Blog" if bundle.key == "08" else bundle.title
        lines.append(f"## {heading}")
        lines.append("")
        for p in bundle.pages:
            extra = p.description or p.subtitle
            if extra:
                extra_clean = re.sub(r"\s+", " ", extra).strip()
                lines.append(f"- [{p.title}]({p.url}): {extra_clean}")
            else:
                lines.append(f"- [{p.title}]({p.url})")
        lines.append("")

    return "\n".join(lines).rstrip() + "\n"


def build_llms_full_txt(
    bundles: list[BundleData],
    site_url: str,
    export_date: str,
    include_blog: bool,
) -> str:
    """Concatenate technical documentation bundles into `llms-full.txt`."""
    selected = [b for b in bundles if include_blog or b.key != "08"]
    all_pages = [p for b in selected for p in b.pages]
    total_words = sum(p.word_count for p in all_pages)

    header = "\n".join(
        [
            "# iLand — Complete Documentation (`llms-full.txt`)",
            "",
            f"> Canonical site: {site_url}",
            f"> Exported on {export_date}. Contains {len(all_pages)} pages (~{total_words:,} words) across {len(selected)} sections.",
            "",
        ]
    )

    parts = [header]
    for b in selected:
        parts.append(f"---\n\n# Section: {b.title}")
        for p in b.pages:
            parts.append(f"---\n\n{p.markdown}")

    return "\n\n".join(parts) + "\n"


def clean_output_dir(output_dir: Path) -> None:
    """Remove previously generated bundle and `llms*.txt` artifacts."""
    for p in output_dir.iterdir():
        if p.is_file() and (
            re.match(r"^0[1-8]-.*\.md$", p.name)
            or p.name in ("llms.txt", "llms-full.txt")
        ):
            p.unlink()


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    default_docs = Path(__file__).resolve().parent
    parser = argparse.ArgumentParser(
        description="Export iLand Quarto docs into NotebookLM Markdown bundles and llms*.txt."
    )
    parser.add_argument(
        "-o",
        "--output",
        type=Path,
        required=True,
        help="Output directory for generated .md bundles and llms*.txt files.",
    )
    parser.add_argument(
        "--docs-dir",
        type=Path,
        default=default_docs,
        help=f"Root of the Quarto docs directory containing _quarto.yml (default: {default_docs}).",
    )
    parser.add_argument(
        "--site-url",
        default=None,
        help="Canonical website URL (default: read from _quarto.yml or https://iland-model.org).",
    )
    parser.add_argument(
        "--no-llms-txt",
        action="store_true",
        help="Only write the 8 thematic .md bundles; skip llms.txt and llms-full.txt.",
    )
    parser.add_argument(
        "--include-blog-in-llms-full",
        action="store_true",
        help="Include Bundle 08 (publications & blog posts) in llms-full.txt.",
    )
    parser.add_argument(
        "--clean",
        action="store_true",
        help="Remove previously generated 0*.md and llms*.txt files in --output first.",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    docs_dir = args.docs_dir.resolve()
    quarto_yml = docs_dir / "_quarto.yml"
    if not quarto_yml.is_file():
        print(f"Error: _quarto.yml not found in {docs_dir}", file=sys.stderr)
        return 1

    cfg = yaml.safe_load(quarto_yml.read_text(encoding="utf-8")) or {}
    raw_site_url = (
        args.site_url
        or cfg.get("website", {}).get("site-url")
        or "https://iland-model.org"
    )
    site_url = str(raw_site_url).rstrip("/")
    export_date = dt.date.today().isoformat()

    output_dir = args.output.resolve()
    output_dir.mkdir(parents=True, exist_ok=True)
    if args.clean:
        clean_output_dir(output_dir)

    bundle_entries = collect_bundle_entries(docs_dir, cfg)

    bundles: list[BundleData] = []
    total_inlined_js = 0
    for spec in BUNDLE_SPECS:
        key = spec[0]
        rendered = [
            render_page(entry, docs_dir, site_url)
            for entry in bundle_entries[key]
        ]
        total_inlined_js += sum(p.inlined_js for p in rendered)
        bundle = build_bundle_markdown(spec, rendered, site_url, export_date)
        (output_dir / bundle.filename).write_text(bundle.markdown, encoding="utf-8")
        bundles.append(bundle)

    written_files: list[tuple[str, int, int, int]] = []
    for b in bundles:
        size_bytes = (output_dir / b.filename).stat().st_size
        written_files.append((b.filename, len(b.pages), b.word_count, size_bytes))

    if not args.no_llms_txt:
        llms_txt = build_llms_txt(bundles, site_url, export_date)
        (output_dir / "llms.txt").write_text(llms_txt, encoding="utf-8")
        llms_full = build_llms_full_txt(
            bundles, site_url, export_date, args.include_blog_in_llms_full
        )
        (output_dir / "llms-full.txt").write_text(llms_full, encoding="utf-8")

        total_pages = sum(len(b.pages) for b in bundles)
        full_pages = sum(
            len(b.pages)
            for b in bundles
            if args.include_blog_in_llms_full or b.key != "08"
        )
        written_files.append(
            ("llms.txt", total_pages, len(llms_txt.split()), (output_dir / "llms.txt").stat().st_size)
        )
        written_files.append(
            ("llms-full.txt", full_pages, len(llms_full.split()), (output_dir / "llms-full.txt").stat().st_size)
        )

    print(f"Exported iLand documentation to: {output_dir}\n")
    print(f"{'File':<36} {'Pages':>6} {'Words':>9} {'Size (KB)':>10}")
    print("-" * 65)
    for fname, pages, words, nbytes in written_files:
        print(f"{fname:<36} {pages:>6} {words:>9,} {nbytes / 1024:>10.1f}")
    print("-" * 65)
    included = sum(len(b.pages) for b in bundles)
    print(
        f"Pages included: {included} | Skipped stubs/nav: {len(EXCLUDED_FILES)} | "
        f"Inlined BITE JS files: {total_inlined_js}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
