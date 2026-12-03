#!/usr/bin/env python3
"""Вшивает веб-панель (../static/index.html) в C-заголовок для C++ сервера."""
from pathlib import Path
base = Path(__file__).resolve().parent.parent
html = (base.parent / "static" / "index.html").read_bytes()
out = base / "src" / "server" / "panel_html.h"
lines = ["#pragma once", "// сгенерировано tools/embed_panel.py — не редактировать",
         f"static const unsigned long PANEL_LEN = {len(html)};",
         "alignas(16) static const unsigned char PANEL[] = {"]
for i in range(0, len(html), 24):
    lines.append(",".join(str(b) for b in html[i:i+24]) + ",")
lines.append("};")
out.write_text("\n".join(lines))
print(f"panel_html.h: {len(html)} байт панели вшито")
