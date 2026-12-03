#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
KlassCtl — виртуальные ученические ПК для демонстрации.
Каждый демо-агент подключается к серверу по настоящему WebSocket-протоколу,
шлёт «скриншоты» (рисуются Pillow) и выполняет команды преподавателя.
"""
import asyncio
import base64
import io
import json
import math
import random
import time
from pathlib import Path

import websockets
from PIL import Image, ImageDraw, ImageFont

BASE = Path(__file__).resolve().parent
W, H = 800, 500          # базовый холст «экрана»
TASKBAR = 34

# ------------------------------ шрифты --------------------------------------
_FONT_DIRS = [
    BASE / "assets" / "fonts",
    Path("/usr/share/fonts/truetype/dejavu"),
    Path("/usr/share/fonts/TTF"),
    Path("C:/Windows/Fonts"),
]
_FONT_CACHE = {}


def _find_font(name):
    for d in _FONT_DIRS:
        p = d / name
        if p.exists():
            return str(p)
    return None


def font(size, bold=False, mono=False):
    key = (size, bold, mono)
    if key not in _FONT_CACHE:
        if mono:
            path = _find_font("DejaVuSansMono.ttf")
        else:
            path = _find_font("DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf")
        try:
            _FONT_CACHE[key] = ImageFont.truetype(path, size) if path \
                else ImageFont.load_default()
        except Exception:
            _FONT_CACHE[key] = ImageFont.load_default()
    return _FONT_CACHE[key]


def text(d, xy, s, size=14, fill=(220, 226, 240), bold=False, mono=False, anchor=None):
    d.text(xy, s, font=font(size, bold, mono), fill=fill, anchor=anchor)


def wrap(s, n):
    words, lines, cur = s.split(), [], ""
    for w in words:
        if len(cur) + len(w) + 1 > n:
            lines.append(cur)
            cur = w
        else:
            cur = (cur + " " + w).strip()
    if cur:
        lines.append(cur)
    return lines


# ------------------------------ палитры -------------------------------------
WALLPAPERS = [
    ((24, 40, 78), (52, 84, 140)),
    ((20, 52, 56), (44, 100, 96)),
    ((46, 28, 70), (92, 56, 128)),
    ((58, 32, 24), (120, 72, 48)),
    ((22, 34, 52), (40, 66, 96)),
    ((36, 44, 28), (76, 96, 56)),
]


def gradient(img, c1, c2):
    d = ImageDraw.Draw(img)
    for y in range(H):
        k = y / H
        c = tuple(int(a + (b - a) * k) for a, b in zip(c1, c2))
        d.line([(0, y), (W, y)], fill=c)


def draw_taskbar(d, t, name):
    d.rectangle([0, H - TASKBAR, W, H], fill=(16, 20, 32))
    d.ellipse([10, H - TASKBAR + 7, 30, H - 7], fill=(79, 140, 255))
    for i, c in enumerate([(70, 90, 130), (90, 70, 120), (60, 110, 90)]):
        x = 44 + i * 30
        d.rounded_rectangle([x, H - TASKBAR + 8, x + 20, H - 8], 4, fill=c)
    text(d, (W - 12, H - TASKBAR // 2), time.strftime("%H:%M"), 13,
         fill=(200, 210, 230), anchor="rm")
    text(d, (W - 70, H - TASKBAR // 2), name, 12, fill=(140, 152, 180), anchor="rm")


def window_frame(d, title, accent=(79, 140, 255)):
    d.rounded_rectangle([36, 26, W - 36, H - TASKBAR - 14], 10, fill=(244, 246, 250))
    d.rounded_rectangle([36, 26, W - 36, 62], 10, fill=(228, 232, 240))
    d.rectangle([36, 48, W - 36, 62], fill=(228, 232, 240))
    for i, c in enumerate([(255, 95, 86), (255, 189, 46), (39, 201, 63)]):
        d.ellipse([W - 100 + i * 22, 38, W - 88 + i * 22, 50], fill=c)
    d.rectangle([36, 62, 44, H - TASKBAR - 14], fill=accent)
    text(d, (56, 44), title, 14, fill=(60, 70, 95), bold=True, anchor="lm")


def cursor(d, t, seed, box=(60, 80, W - 60, H - 60)):
    x0, y0, x1, y1 = box
    x = x0 + (x1 - x0) * (0.5 + 0.42 * math.sin(t * 0.35 + seed))
    y = y0 + (y1 - y0) * (0.5 + 0.42 * math.cos(t * 0.27 + seed * 1.7))
    pts = [(x, y), (x + 11, y + 11), (x + 5, y + 11), (x + 7, y + 17),
           (x + 4, y + 18), (x + 2, y + 12), (x, y + 14)]
    d.polygon(pts, fill=(250, 250, 252), outline=(20, 24, 36))


# ------------------------------ «приложения» --------------------------------
def app_browser(d, t, seed, persona, url=None):
    site = persona.get("site", "Энциклопедия — статья")
    url = url or persona.get("url", "https://wiki.example.org/lesson")
    window_frame(d, f"Браузер — {site}")
    d.rounded_rectangle([56, 74, W - 56, 100], 12, fill=(255, 255, 255),
                        outline=(200, 206, 220))
    d.arc([70, 80, 82, 92], 180, 360, fill=(90, 160, 110), width=2)
    d.rounded_rectangle([68, 86, 84, 97], 2, fill=(90, 160, 110))
    text(d, (94, 87), url[:70], 13, fill=(90, 100, 125), anchor="lm")
    rnd = random.Random(seed)
    d.rectangle([56, 112, W - 56, 158], fill=(79, 140, 255))
    text(d, (70, 135), site, 20, fill=(255, 255, 255), bold=True, anchor="lm")
    y = 176
    for i in range(9):
        w = rnd.randint(280, 430)
        d.rounded_rectangle([70, y, 70 + w, y + 9], 4, fill=(190, 198, 214))
        y += 24
    d.rounded_rectangle([540, 176, W - 70, 300], 8, fill=(160, 190, 230))
    d.polygon([(555, 290), (610, 220), (660, 290)], fill=(90, 130, 180))
    d.polygon([(620, 290), (680, 235), (720, 290)], fill=(70, 110, 160))
    d.ellipse([680, 190, 706, 216], fill=(255, 224, 130))
    for i in range(3):
        d.rounded_rectangle([540, 316 + i * 26, W - 70 - rnd.randint(0, 120),
                             326 + i * 26], 4, fill=(200, 206, 220))


CODE_TOKENS = [
    ("def ", (198, 120, 221)), ("solve", (97, 175, 239)), ("(n):", (224, 108, 117)),
    ("    return ", (198, 120, 221)), ("n * ", (209, 154, 102)), ("factorial", (97, 175, 239)),
    ("(n - 1)", (224, 108, 117)), ("for ", (198, 120, 221)), ("i ", (224, 108, 117)),
    ("in ", (198, 120, 221)), ("range", (97, 175, 239)), ("(10):", (209, 154, 102)),
    ("    print", (97, 175, 239)), ("(i)", (224, 108, 117)),
    ("result ", (224, 108, 117)), ("= ", (86, 182, 194)), ("[]", (209, 154, 102)),
    ("# TODO: проверить", (92, 99, 112)), ("class ", (198, 120, 221)),
    ("Student:", (229, 192, 123)), ("    name = ", (224, 108, 117)), ('"Аня"', (152, 195, 121)),
    ("import ", (198, 120, 221)), ("math", (229, 192, 123)),
    ("if ", (198, 120, 221)), ("x > 0:", (209, 154, 102)),
]


def app_code(d, t, seed, persona):
    window_frame(d, "Редактор кода — lesson.py", accent=(152, 195, 121))
    d.rectangle([46, 62, W - 36, H - TASKBAR - 14], fill=(30, 33, 48))
    nlines = 7 + int(t / 2.5 + seed) % 13
    rnd = random.Random(seed * 7 + 1)
    for i in range(min(nlines, 16)):
        y = 78 + i * 22
        text(d, (66, y), str(i + 1), 13, fill=(90, 96, 120), mono=True)
        x = 100
        for _ in range(rnd.randint(2, 5)):
            tok, c = CODE_TOKENS[rnd.randrange(len(CODE_TOKENS))]
            text(d, (x, y), tok, 14, fill=c, mono=True)
            x += int(len(tok) * 8.6)
        if i == nlines - 1 and t % 1.2 < 0.6:
            d.rectangle([x + 2, y, x + 10, y + 16], fill=(220, 226, 240))
    d.rectangle([46, H - TASKBAR - 36, W - 36, H - TASKBAR - 14], fill=(24, 26, 38))
    text(d, (60, H - TASKBAR - 25), "Python 3.11   UTF-8   строка %d" % nlines, 12,
         fill=(120, 128, 152), mono=True, anchor="lm")


def app_document(d, t, seed, persona):
    window_frame(d, "Текстовый редактор — Реферат.docx", accent=(64, 120, 200))
    d.rectangle([120, 76, W - 120, H - TASKBAR - 24], fill=(255, 255, 255),
                outline=(210, 214, 226))
    text(d, (W // 2, 104), "Реферат: тема урока", 18, fill=(40, 48, 70),
         bold=True, anchor="mm")
    rnd = random.Random(seed + 3)
    y = 136
    for i in range(11):
        if i == 5:
            text(d, (146, y), "Введение", 14, fill=(60, 70, 95), bold=True)
            y += 26
            continue
        w = rnd.randint(300, 500)
        d.rounded_rectangle([146, y, 146 + w, y + 8], 3, fill=(170, 178, 196))
        y += 21
    if t % 1.1 < 0.55:
        d.rectangle([146 + 200, y - 21, 148 + 200, y - 9], fill=(40, 48, 70))


def app_game(d, t, seed, persona):
    d.rectangle([0, 0, W, H - TASKBAR], fill=(116, 180, 236))
    for y in range(0, 200, 4):
        k = y / 200
        d.line([(0, y), (W, y)], fill=(int(96 + 40 * k), int(160 + 30 * k), 236))
    d.ellipse([W - 130, 40, W - 70, 100], fill=(255, 236, 150))
    rnd = random.Random(seed)
    ground = 300
    for gx in range(0, W, 40):
        hgt = ground + rnd.choice([-40, 0, 0, 40])
        d.rectangle([gx, hgt, gx + 40, hgt + 12], fill=(96, 168, 64))
        d.rectangle([gx, hgt + 12, gx + 40, H - TASKBAR], fill=(122, 88, 56))
        d.rectangle([gx, hgt + 12, gx + 40, hgt + 16], fill=(104, 74, 46))
    px = int(W / 2 + 180 * math.sin(t * 0.5 + seed))
    py = 236 + int(10 * abs(math.sin(t * 3)))
    d.rectangle([px, py, px + 26, py + 34], fill=(60, 110, 200))
    d.rectangle([px + 3, py - 18, px + 23, py], fill=(232, 190, 150))
    d.rectangle([px + 5, py - 14, px + 10, py - 9], fill=(40, 40, 60))
    d.rectangle([px + 16, py - 14, px + 21, py - 9], fill=(40, 40, 60))
    for i in range(5):
        d.rectangle([16 + i * 26, 16, 34 + i * 26, 34], fill=(220, 60, 60),
                    outline=(120, 20, 20))
    text(d, (W - 20, 26), "Счёт: %d" % (int(t * 7 + seed * 31) % 1000), 18,
         fill=(255, 255, 255), bold=True, anchor="rm")
    text(d, (W // 2, H - TASKBAR - 16), "Кубический мир 1.7", 12,
         fill=(255, 255, 255), anchor="mm")


CHAT_PHRASES = [
    "ты сделал домашку?", "да, почти))", "скинь номер задачи",
    "№ 42, там уравнение", "спасибо!", "а что задали по истории?",
    "параграф 12 читать", "ок, увидимся завтра", "кто идёт на футбол?",
    "я иду!", "урок уже начался?", "да, заходи скорее",
]


def app_chat(d, t, seed, persona):
    window_frame(d, "Мессенджер — чат класса", accent=(64, 170, 130))
    d.rectangle([46, 62, W - 36, H - TASKBAR - 60], fill=(236, 240, 246))
    n = 3 + int(t / 4 + seed) % 7
    rnd = random.Random(seed)
    y = 84
    for i in range(n):
        mine = (i + seed) % 2 == 0
        msg = CHAT_PHRASES[(i + seed) % len(CHAT_PHRASES)]
        wpx = len(msg) * 8 + 28
        x = W - 70 - wpx if mine else 70
        c = (79, 140, 255) if mine else (255, 255, 255)
        d.rounded_rectangle([x, y, x + wpx, y + 30], 12, fill=c,
                            outline=(210, 216, 228) if not mine else None)
        text(d, (x + 14, y + 15), msg, 13,
             fill=(255, 255, 255) if mine else (50, 58, 80), anchor="lm")
        y += 42
    d.rounded_rectangle([56, H - TASKBAR - 52, W - 130, H - TASKBAR - 22], 14,
                        fill=(255, 255, 255), outline=(200, 206, 220))
    text(d, (72, H - TASKBAR - 37), "Сообщение…", 13, fill=(150, 158, 178), anchor="lm")
    d.rounded_rectangle([W - 118, H - TASKBAR - 52, W - 56, H - TASKBAR - 22], 14,
                        fill=(79, 140, 255))
    cx, cy = W - 87, H - TASKBAR - 37
    d.polygon([(cx - 6, cy - 7), (cx + 8, cy), (cx - 6, cy + 7)],
              fill=(255, 255, 255))


def app_video(d, t, seed, persona):
    window_frame(d, "Видеоплеер — урок.mp4", accent=(220, 90, 90))
    d.rectangle([46, 62, W - 36, H - TASKBAR - 14], fill=(14, 14, 20))
    d.polygon([(W // 2 - 26, 210), (W // 2 - 26, 286), (W // 2 + 40, 248)],
              fill=(235, 238, 246))
    d.ellipse([W // 2 - 60, 186, W // 2 + 70, 310], outline=(90, 96, 120), width=3)
    p = (t % 90) / 90
    d.rounded_rectangle([70, H - 88, W - 70, H - 80], 4, fill=(52, 56, 72))
    d.rounded_rectangle([70, H - 88, 70 + int((W - 140) * p), H - 80], 4,
                        fill=(220, 90, 90))
    mm, ss = int(t % 90) // 60, int(t % 90) % 60
    text(d, (70, H - 104), f"{mm:02d}:{ss:02d} / 01:30", 12,
         fill=(160, 168, 190), mono=True)


def app_desktop(d, t, seed, persona):
    icons = [("Документы", (240, 200, 90)), ("Браузер", (90, 150, 240)),
             ("Игры", (150, 100, 220)), ("Корзина", (140, 150, 165))]
    for i, (label, c) in enumerate(icons):
        x, y = 60, 50 + i * 92
        d.rounded_rectangle([x, y, x + 52, y + 52], 10, fill=c)
        text(d, (x + 26, y + 66), label, 12, fill=(235, 240, 250), anchor="mm")


APPS = {"browser": app_browser, "code": app_code, "document": app_document,
        "game": app_game, "chat": app_chat, "video": app_video,
        "desktop": app_desktop}


# ------------------------------ оверлеи -------------------------------------
def overlay_locked(img, name):
    gradient(img, (8, 18, 44), (16, 34, 74))
    d = ImageDraw.Draw(img)
    cx = W // 2
    d.arc([cx - 34, 130, cx + 34, 210], 180, 360, fill=(120, 170, 255), width=12)
    d.rounded_rectangle([cx - 52, 190, cx + 52, 268], 12, fill=(120, 170, 255))
    d.ellipse([cx - 9, 214, cx + 9, 232], fill=(16, 34, 74))
    d.rectangle([cx - 4, 226, cx + 4, 248], fill=(16, 34, 74))
    text(d, (cx, 316), "Экран заблокирован", 32, fill=(235, 242, 255),
         bold=True, anchor="mm")
    text(d, (cx, 356), "Преподаватель заблокировал этот компьютер", 16,
         fill=(150, 170, 210), anchor="mm")
    text(d, (cx, 430), f"{name}  ·  {time.strftime('%H:%M')}", 14,
         fill=(110, 130, 170), anchor="mm")


def overlay_message(img, msg):
    dark = Image.new("RGB", img.size, (0, 0, 0))
    img.paste(Image.blend(img, dark, 0.55))
    d = ImageDraw.Draw(img)
    x0, y0, x1, y1 = W // 2 - 250, 140, W // 2 + 250, 340
    d.rounded_rectangle([x0, y0, x1, y1], 14, fill=(248, 250, 253))
    d.rounded_rectangle([x0, y0, x1, y0 + 44], 14, fill=(79, 140, 255))
    d.rectangle([x0, y0 + 28, x1, y0 + 44], fill=(79, 140, 255))
    text(d, (x0 + 20, y0 + 22), "Сообщение от преподавателя", 15,
         fill=(255, 255, 255), bold=True, anchor="lm")
    y = y0 + 70
    for line in wrap(msg, 44)[:4]:
        text(d, (x0 + 24, y), line, 16, fill=(40, 48, 70))
        y += 26
    d.rounded_rectangle([x1 - 120, y1 - 52, x1 - 24, y1 - 16], 8, fill=(79, 140, 255))
    text(d, (x1 - 72, y1 - 34), "ОК", 15, fill=(255, 255, 255), bold=True, anchor="mm")


def overlay_demo(img, frame_img):
    if frame_img is not None:
        try:
            img.paste(frame_img.resize((W, H)))
        except Exception:
            pass
    else:
        gradient(img, (18, 26, 52), (34, 48, 90))
        d = ImageDraw.Draw(img)
        text(d, (W // 2, H // 2), "Ожидание кадра трансляции…", 20,
             fill=(150, 170, 210), anchor="mm")
    d = ImageDraw.Draw(img)
    d.rectangle([0, 0, W, 34], fill=(79, 140, 255))
    d.rectangle([14, 9, 34, 23], outline=(255, 255, 255), width=2)
    d.rectangle([20, 23, 28, 26], fill=(255, 255, 255))
    text(d, (44, 17), "Демонстрация экрана преподавателя", 14,
         fill=(255, 255, 255), bold=True, anchor="lm")


def overlay_reboot(img, name):
    img.paste(Image.new("RGB", img.size, (8, 10, 16)))
    d = ImageDraw.Draw(img)
    t = time.time()
    cx, cy = W // 2, 220
    for i in range(8):
        a = t * 4 + i * math.pi / 4
        x, y = cx + 40 * math.cos(a), cy + 40 * math.sin(a)
        r = 3 + i * 0.8
        d.ellipse([x - r, y - r, x + r, y + r], fill=(90 + i * 18, 140, 255))
    text(d, (cx, 320), "Перезагрузка…", 22, fill=(200, 210, 235), anchor="mm")
    text(d, (cx, 356), name, 14, fill=(110, 120, 150), anchor="mm")


# ------------------------------ персоны -------------------------------------
PERSONAS = [
    ("PC-01", "Аня С.", "document", "Windows 11"),
    ("PC-02", "Боря К.", "code", "Linux"),
    ("PC-03", "Вика М.", "browser", "Windows 11"),
    ("PC-04", "Глеб Д.", "game", "Windows 10"),
    ("PC-05", "Даша П.", "chat", "Windows 11"),
    ("PC-06", "Егор В.", "video", "Linux"),
    ("PC-07", "Женя Л.", "code", "Windows 10"),
    ("PC-08", "Ира Н.", "document", "Windows 11"),
    ("PC-09", "Кирилл Т.", "game", "Windows 11"),
    ("PC-10", "Лена Ф.", "browser", "Linux"),
    ("PC-11", "Миша Р.", "desktop", "Windows 10"),
    ("PC-12", "Настя Ю.", "chat", "Windows 11"),
]
SITES = {"PC-03": ("Энциклопедия — статья", "https://wiki.example.org/lesson"),
         "PC-10": ("Соцсеть — лента", "https://social.example.net/feed")}


class DemoAgent:
    def __init__(self, idx, port, token):
        name, user, activity, osname = PERSONAS[idx % len(PERSONAS)]
        if idx >= len(PERSONAS):
            name = f"PC-{idx + 1:02d}"
        self.name, self.user, self.osname = name, user, osname
        self.activity = activity
        self.seed = idx + 1
        self.port, self.token = port, token
        self.state = "normal"
        self.msg = ""
        self.width, self.interval = 640, 2.0
        self.demo_img = None
        self.url_override = None
        self.url_until = 0
        self.site = SITES.get(name, ("Веб — страница", "https://example.org"))[0]
        self.url = SITES.get(name, ("", "https://example.org"))[1]
        self._timers = []

    # ------------------------- рендер кадра --------------------------------
    def render(self):
        t = time.time()
        img = Image.new("RGB", (W, H))
        if self.state == "locked":
            overlay_locked(img, self.name)
        elif self.state == "rebooting":
            overlay_reboot(img, self.name)
        elif self.state == "demo":
            overlay_demo(img, self.demo_img)
        else:
            gradient(img, *WALLPAPERS[self.seed % len(WALLPAPERS)])
            d = ImageDraw.Draw(img)
            activity = self.activity
            url = None
            if self.url_override and t < self.url_until:
                activity, url = "browser", self.url_override
            persona = {"site": self.site, "url": self.url}
            APPS[activity](d, t, self.seed, persona, url) if activity == "browser" \
                else APPS[activity](d, t, self.seed, persona)
            draw_taskbar(d, t, self.name)
            cursor(d, t, self.seed)
            if self.state == "message":
                overlay_message(img, self.msg)
        out = img.resize((self.width, int(self.width * H / W)))
        buf = io.BytesIO()
        out.save(buf, "JPEG", quality=62)
        return base64.b64encode(buf.getvalue()).decode(), out.size

    # ------------------------- команды -------------------------------------
    async def handle_cmd(self, ws, msg):
        action, params = msg.get("action"), msg.get("params") or {}
        # выключенный ПК выполняет только power_on; перезагружающийся ждёт
        if self.state == "off" and action not in ("power_on", "set_quality"):
            return
        if self.state == "rebooting" and action != "set_quality":
            return

        async def ack(detail, ok=True):
            await ws.send(json.dumps({"type": "ack", "ok": ok, "detail": detail},
                                     ensure_ascii=False))

        if action == "lock":
            self.state = "locked"
            await ack("экран заблокирован")
        elif action == "unlock":
            self.state = "normal"
            await ack("экран разблокирован")
        elif action == "message":
            self.msg = str(params.get("text", ""))[:300]
            prev = self.state if self.state in ("locked", "demo") else "normal"
            self.state = "message"
            await ack(f"сообщение показано: «{self.msg[:50]}»")

            async def auto_ok():
                await asyncio.sleep(6)
                if self.state == "message":
                    self.state = prev
            self._timers.append(asyncio.create_task(auto_ok()))
        elif action == "open_url":
            self.url_override = str(params.get("url", ""))[:120]
            self.url_until = time.time() + 25
            await ack(f"открыт URL: {self.url_override}")
        elif action == "run":
            await ack(f"команда выполнена (демо): {str(params.get('cmd', ''))[:50]}")
        elif action == "demo_start":
            self.state = "demo"
            await ack("режим демонстрации включён")
        elif action == "demo_stop":
            if self.state == "demo":
                self.state = "normal"
            await ack("режим демонстрации выключен")
        elif action == "power_off":
            self.state = "off"
            await ack("компьютер выключен (демо)")
        elif action == "power_on":
            if self.state == "off":
                self.state = "normal"
                await ack("компьютер включён (демо)")
        elif action in ("reboot", "logoff"):
            self.state = "rebooting"
            await ack("перезагрузка (демо)" if action == "reboot" else "выход из сеанса (демо)")

            async def back():
                await asyncio.sleep(4)
                if self.state == "rebooting":
                    self.state = "normal"
            self._timers.append(asyncio.create_task(back()))
        elif action == "set_quality":
            self.width = max(320, min(1280, int(params.get("width", 640))))
            self.interval = max(0.5, min(5.0, float(params.get("interval", 2.0))))
        # мгновенно сообщаем состояние — панель реагирует без ожидания следующего кадра
        try:
            await ws.send(json.dumps({"type": "state", "state": self.state}))
        except Exception:
            pass

    async def reader(self, ws):
        async for raw in ws:
            try:
                msg = json.loads(raw)
            except Exception:
                continue
            if msg.get("type") == "cmd":
                await self.handle_cmd(ws, msg)
            elif msg.get("type") == "demo_frame":
                try:
                    self.demo_img = Image.open(
                        io.BytesIO(base64.b64decode(msg["img"]))).convert("RGB")
                except Exception:
                    pass

    # ------------------------- основной цикл -------------------------------
    async def run(self):
        await asyncio.sleep(1.0 + self.seed * 0.15)
        rnd = random.Random(self.seed)
        while True:
            try:
                async with websockets.connect(
                        f"ws://127.0.0.1:{self.port}/ws/agent",
                        max_size=16 * 2**20) as ws:
                    await ws.send(json.dumps({
                        "type": "hello", "name": self.name, "user": self.user,
                        "os": self.osname, "ip": f"192.168.1.{100 + self.seed}",
                        "mac": f"02:42:AC:11:00:{self.seed:02X}", "token": self.token,
                    }, ensure_ascii=False))
                    reader = asyncio.create_task(self.reader(ws))
                    try:
                        while True:
                            t = time.time()
                            cpu = int(12 + 38 * abs(math.sin(t * 0.21 + self.seed)))
                            ram = int(30 + 30 * abs(math.sin(t * 0.13 + self.seed * 2)))
                            if self.state != "off":
                                img, (w, h) = await asyncio.to_thread(self.render)
                                await ws.send(json.dumps(
                                    {"type": "frame", "img": img, "w": w, "h": h}))
                            await ws.send(json.dumps(
                                {"type": "state", "state": self.state,
                                 "cpu": cpu if self.state != "off" else 0,
                                 "ram": ram if self.state != "off" else 0}))
                            await asyncio.sleep(self.interval + rnd.uniform(-0.3, 0.3))
                    finally:
                        reader.cancel()
            except Exception:
                await asyncio.sleep(2.5)


def spawn_demo_agents(port, n, token=""):
    return [asyncio.create_task(DemoAgent(i, port, token).run()) for i in range(n)]
