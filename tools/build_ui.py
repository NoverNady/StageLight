#!/usr/bin/env python3
"""
StageLight UI Bundler & Shared Header Sync Tool
------------------------------------------------
1. Reads web/index.html, web/styles.css, and web/app.js.
2. Safely minifies CSS, JS, and HTML and bundles them into a single offline page.
3. GZIP-compresses the bundle (level 9) into master/web_ui.h (PROGMEM byte array).
4. Syncs shared/protocol.h into master/protocol.h and slave/protocol.h so both
   sketches compile directly in Arduino IDE 1.8.x / 2.x with zero path hacks.

Usage:
    python3 tools/build_ui.py
"""

from __future__ import annotations

import gzip
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WEB_DIR = ROOT / "web"
SHARED_PROTOCOL = ROOT / "shared" / "protocol.h"
MASTER_DIR = ROOT / "master"
SLAVE_DIR = ROOT / "slave"
OUT_WEB_UI_H = MASTER_DIR / "web_ui.h"


def minify_css(css: str) -> str:
    # Remove /* ... */ comments
    css = re.sub(r"/\*.*?\*/", "", css, flags=re.DOTALL)
    # Trim lines and drop empty lines
    lines = [line.strip() for line in css.splitlines() if line.strip()]
    css = " ".join(lines)
    # Remove spaces around structural tokens while keeping spaces inside calc()/expressions safe
    css = re.sub(r"\s*([{}:;,>~])\s*", r"\1", css)
    css = css.replace(";}", "}")
    return css.strip()


def minify_js_safe(js: str) -> str:
    """
    Ultra-safe JS whitespace trimmer & full-line comment stripper.
    Avoids touching inline '//' or regex literals like /https?:\\/\\// so valid JS
    can never be corrupted. GZIP level 9 handles the heavy compression.
    """
    out_lines: list[str] = []
    in_block_comment = False

    for raw_line in js.splitlines():
        line = raw_line.strip()
        if not line:
            continue

        if in_block_comment:
            if "*/" in line:
                in_block_comment = False
                after = line.split("*/", 1)[1].strip()
                if after:
                    out_lines.append(after)
            continue

        if line.startswith("//"):
            continue

        if line.startswith("/*"):
            if "*/" in line:
                after = line.split("*/", 1)[1].strip()
                if after:
                    out_lines.append(after)
            else:
                in_block_comment = True
            continue

        out_lines.append(line)

    return "\n".join(out_lines)


def verify_js_with_node(js_source: str) -> None:
    """Runs `node --check` if Node.js is available to guarantee zero syntax errors."""
    node_bin = shutil.which("node")
    if not node_bin:
        return
    with tempfile.NamedTemporaryFile("w", suffix=".js", encoding="utf-8", delete=False) as tf:
        tf.write(js_source)
        tmp_path = Path(tf.name)
    try:
        res = subprocess.run([node_bin, "--check", str(tmp_path)], capture_output=True, text=True)
        if res.returncode != 0:
            raise RuntimeError(f"Bundled JS failed `node --check`!\n{res.stderr}")
    finally:
        tmp_path.unlink(missing_ok=True)


def minify_html(html: str) -> str:
    html = re.sub(r"<!--.*?-->", "", html, flags=re.DOTALL)
    lines = [line.strip() for line in html.splitlines() if line.strip()]
    return "\n".join(lines)


def build_web_ui_header() -> None:
    html_raw = (WEB_DIR / "index.html").read_text(encoding="utf-8")
    css_raw = (WEB_DIR / "styles.css").read_text(encoding="utf-8")
    js_raw = (WEB_DIR / "app.js").read_text(encoding="utf-8")

    raw_total = len(html_raw.encode("utf-8")) + len(css_raw.encode("utf-8")) + len(js_raw.encode("utf-8"))

    css_min = minify_css(css_raw)
    js_min = minify_js_safe(js_raw)
    verify_js_with_node(js_min)
    html_min = minify_html(html_raw)

    css_link_pattern = r'<link\s+rel="stylesheet"\s+href="styles\.css"\s*/?>'
    js_script_pattern = r'<script\s+src="app\.js"\s*>\s*</script>'

    if not re.search(css_link_pattern, html_min):
        raise RuntimeError('Could not find <link rel="stylesheet" href="styles.css"> in web/index.html')
    if not re.search(js_script_pattern, html_min):
        raise RuntimeError('Could not find <script src="app.js"></script> in web/index.html')

    bundled = re.sub(css_link_pattern, lambda _: f"<style>{css_min}</style>", html_min, count=1)
    bundled = re.sub(js_script_pattern, lambda _: f"<script>{js_min}</script>", bundled, count=1)

    bundled_bytes = bundled.encode("utf-8")
    gz_bytes = gzip.compress(bundled_bytes, compresslevel=9, mtime=0)

    # Format as C PROGMEM byte array (16 bytes per line)
    hex_lines: list[str] = []
    for offset in range(0, len(gz_bytes), 16):
        chunk = gz_bytes[offset : offset + 16]
        hex_lines.append("  " + ", ".join(f"0x{b:02X}" for b in chunk))
    body = ",\n".join(hex_lines)

    header = f"""// ============================================================================
// AUTO-GENERATED FILE — DO NOT EDIT DIRECTLY!
// Source: web/index.html + web/styles.css + web/app.js
// Rebuild command: python3 tools/build_ui.py
// Raw: {raw_total} bytes | Minified: {len(bundled_bytes)} bytes | GZIP: {len(gz_bytes)} bytes
// ============================================================================
#ifndef STAGELIGHT_WEB_UI_H
#define STAGELIGHT_WEB_UI_H

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

static const size_t WEB_UI_GZ_LEN = {len(gz_bytes)};

static const uint8_t WEB_UI_GZ[{len(gz_bytes)}] PROGMEM = {{
{body}
}};

#endif // STAGELIGHT_WEB_UI_H
"""

    OUT_WEB_UI_H.write_text(header, encoding="utf-8")
    ratio = (1.0 - (len(gz_bytes) / raw_total)) * 100.0
    print(f"[build_ui] Generated {OUT_WEB_UI_H.relative_to(ROOT)}")
    print(f"           Raw: {raw_total:,} B -> Minified: {len(bundled_bytes):,} B -> GZIP: {len(gz_bytes):,} B ({ratio:.1f}% smaller)")


def sync_protocol_headers() -> None:
    proto_src = SHARED_PROTOCOL.read_text(encoding="utf-8")
    banner = (
        "// AUTO-SYNCED COPY of shared/protocol.h (generated by tools/build_ui.py)\n"
        "// Edit shared/protocol.h and re-run `python3 tools/build_ui.py` to update.\n\n"
    )
    synced_content = banner + proto_src
    for target in (MASTER_DIR / "protocol.h", SLAVE_DIR / "protocol.h"):
        target.write_text(synced_content, encoding="utf-8")
        print(f"[build_ui] Synced    {target.relative_to(ROOT)}")


def main() -> None:
    build_web_ui_header()
    sync_protocol_headers()
    print("[build_ui] Done! Both master/ and slave/ are ready for Arduino IDE.")


if __name__ == "__main__":
    main()
