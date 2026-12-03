#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
KlassCtl — агент ученического компьютера (аналог Veyon Service).

Установка на ученический ПК:
    pip install websockets pillow mss psutil
    python3 agent.py --server ws://IP_ПРЕПОДАВАТЕЛЯ:8765 [--name PC-01] [--token SECRET]

Возможности: скриншоты для панели преподавателя, блокировка экрана,
сообщения, открытие URL, запуск команд, демонстрация экрана преподавателя,
выключение / перезагрузка / выход из сеанса.
"""
import argparse
import asyncio
import base64
import getpass
import io
import json
import platform
import queue
import socket
import subprocess
import sys
import threading
import time
import uuid
import webbrowser

try:
    import websockets
except ImportError:
    sys.exit("Нужен websockets:  pip install websockets")

try:
    from PIL import Image
except ImportError:
    sys.exit("Нужен Pillow:  pip install pillow")

try:
    import mss
    HAS_MSS = True
except ImportError:
    HAS_MSS = False

try:
    import psutil
except ImportError:
    psutil = None

GUI = True
try:
    import tkinter as tk
    from PIL import ImageTk
except Exception:
    GUI = False

IS_WIN = platform.system() == "Windows"
IS_MAC = platform.system() == "Darwin"


def mac_addr():
    n = uuid.getnode()
    return ":".join(f"{(n >> i) & 0xFF:02X}" for i in range(40, -8, -8))


def grab_screen(width):
    """Скриншот -> JPEG bytes (уменьшенный до width)."""
    img = None
    if HAS_MSS:
        try:
            with mss.mss() as s:
                mon = s.monitors[1] if len(s.monitors) > 1 else s.monitors[0]
                raw = s.grab(mon)
                img = Image.frombytes("RGB", raw.size, raw.bgra, "raw", "BGRX")
        except Exception:
            img = None
    if img is None:
        try:
            from PIL import ImageGrab
            img = ImageGrab.grab()
        except Exception:
            img = None
    if img is None:  # нет дисплея (сервер без X / служба)
        img = Image.new("RGB", (640, 400), (18, 24, 40))
        from PIL import ImageDraw
        d = ImageDraw.Draw(img)
        d.text((20, 180), "KlassCtl agent: no display access", fill=(150, 170, 210))
    if img.width > width:
        img = img.resize((width, int(img.height * width / img.width)))
    buf = io.BytesIO()
    img.convert("RGB").save(buf, "JPEG", quality=60)
    return buf.getvalue()


class Agent:
    def __init__(self, args):
        self.args = args
        self.name = args.name or socket.gethostname()
        self.state = "normal"          # normal | locked | message | demo
        self.prev_state = "normal"
        self.width = args.width
        self.interval = args.interval
        self.q = queue.Queue()         # команды для GUI-потока
        self.lock_win = None
        self.msg_win = None
        self.demo_win = None
        self.demo_label = None
        self.demo_photo = None
        self.last_ack = None           # (detail, ok) — отправляется из ws-потока

    # ---------------------- сетевой поток -----------------------------------
    async def ws_loop(self):
        url = self.args.server.rstrip("/") + "/ws/agent"
        while True:
            try:
                async with websockets.connect(url, max_size=16 * 2**20) as ws:
                    await ws.send(json.dumps({
                        "type": "hello", "name": self.name,
                        "user": getpass.getuser(),
                        "os": f"{platform.system()} {platform.release()}",
                        "mac": mac_addr(), "token": self.args.token,
                    }, ensure_ascii=False))
                    print(f"[KlassCtl] подключено к {url}")
                    reader = asyncio.create_task(self.reader(ws))
                    try:
                        while True:
                            frame = await asyncio.to_thread(grab_screen, self.width)
                            await ws.send(json.dumps({
                                "type": "frame",
                                "img": base64.b64encode(frame).decode()}))
                            cpu = psutil.cpu_percent() if psutil else 0
                            ram = psutil.virtual_memory().percent if psutil else 0
                            await ws.send(json.dumps({
                                "type": "state", "state": self.state,
                                "cpu": int(cpu), "ram": int(ram)}))
                            if self.last_ack:
                                detail, ok = self.last_ack
                                self.last_ack = None
                                await ws.send(json.dumps(
                                    {"type": "ack", "ok": ok, "detail": detail},
                                    ensure_ascii=False))
                            await asyncio.sleep(self.interval)
                    finally:
                        reader.cancel()
            except Exception as e:
                print(f"[KlassCtl] нет связи ({e}); повтор через 3 с")
                await asyncio.sleep(3)

    async def reader(self, ws):
        async for raw in ws:
            try:
                msg = json.loads(raw)
            except Exception:
                continue
            if msg.get("type") == "demo_frame":
                try:
                    img = Image.open(io.BytesIO(base64.b64decode(msg["img"])))
                    self.q.put(("demo_frame", img))
                except Exception:
                    pass
                continue
            if msg.get("type") != "cmd":
                continue
            action = msg.get("action")
            params = msg.get("params") or {}

            async def ack(detail, ok=True):
                await ws.send(json.dumps({"type": "ack", "ok": ok, "detail": detail},
                                         ensure_ascii=False))

            if action in ("lock", "unlock", "message", "demo_start", "demo_stop"):
                self.q.put((action, params))
                await ack({
                    "lock": "экран заблокирован", "unlock": "экран разблокирован",
                    "message": "сообщение показано",
                    "demo_start": "демонстрация включена",
                    "demo_stop": "демонстрация выключена"}[action])
            elif action == "open_url":
                url = str(params.get("url", ""))
                if url.startswith(("http://", "https://")):
                    webbrowser.open(url)
                    await ack(f"открыт URL: {url[:80]}")
                else:
                    await ack("URL отклонён (нужен http/https)", ok=False)
            elif action == "run":
                cmd = str(params.get("cmd", ""))
                try:
                    subprocess.Popen(cmd, shell=True)
                    await ack(f"команда запущена: {cmd[:60]}")
                except Exception as e:
                    await ack(f"ошибка запуска: {e}", ok=False)
            elif action == "set_quality":
                self.width = max(320, min(1600, int(params.get("width", 640))))
                self.interval = max(0.5, min(5.0, float(params.get("interval", 2.0))))
            elif action in ("power_off", "reboot", "logoff"):
                await ack({"power_off": "выключение через 5 с",
                           "reboot": "перезагрузка через 5 с",
                           "logoff": "выход из сеанса"}[action])
                await asyncio.sleep(0.5)
                self.power(action)
            elif action == "power_on":
                pass  # включение делает сервер через Wake-on-LAN

    @staticmethod
    def power(action):
        try:
            if IS_WIN:
                flag = {"power_off": "/s", "reboot": "/r", "logoff": "/l"}[action]
                subprocess.Popen(f"shutdown {flag} /t 5 /f", shell=True)
            elif IS_MAC:
                if action == "logoff":
                    subprocess.Popen(["osascript", "-e",
                                      'tell app "loginwindow" to «event aevtrlgo»'])
                else:
                    subprocess.Popen(["osascript", "-e",
                                      f'tell app "System Events" to {"restart" if action == "reboot" else "shut down"}'])
            else:
                if action == "logoff":
                    subprocess.Popen("loginctl terminate-user $USER || pkill -KILL -u $USER",
                                     shell=True)
                else:
                    subprocess.Popen(
                        ["systemctl", "reboot" if action == "reboot" else "poweroff"])
        except Exception as e:
            print(f"[KlassCtl] ошибка питания: {e}")

    # ---------------------- GUI-поток (tkinter) ------------------------------
    def gui_main(self):
        if not GUI:
            # без графической среды: просто отмечаем состояние
            while True:
                try:
                    action, params = self.q.get(timeout=0.5)
                except queue.Empty:
                    continue
                if action == "lock":
                    self.state = "locked"
                elif action == "unlock":
                    self.state = "normal"
                elif action == "message":
                    self.state = "message"
                    print(f"[KlassCtl] сообщение: {params.get('text', '')}")
                    threading.Timer(8, lambda: setattr(self, "state", "normal")).start()
                elif action == "demo_start":
                    self.state = "demo"
                elif action == "demo_stop":
                    self.state = "normal"
            return

        root = tk.Tk()
        root.withdraw()

        def keep_on_top():
            for w in (self.lock_win, self.demo_win, self.msg_win):
                if w is not None:
                    try:
                        w.lift()
                        w.attributes("-topmost", True)
                        w.focus_force()
                    except Exception:
                        pass
            root.after(700, keep_on_top)

        def poll():
            try:
                while True:
                    action, params = self.q.get_nowait()
                    self.gui_handle(root, action, params)
            except queue.Empty:
                pass
            root.after(100, poll)

        root.after(100, poll)
        root.after(700, keep_on_top)
        root.mainloop()

    def _fullscreen(self, root, color):
        w = tk.Toplevel(root)
        w.configure(bg=color)
        try:
            w.attributes("-fullscreen", True)
            w.attributes("-topmost", True)
        except Exception:
            w.geometry(f"{w.winfo_screenwidth()}x{w.winfo_screenheight()}+0+0")
        w.protocol("WM_DELETE_WINDOW", lambda: None)
        for seq in ("<Escape>", "<Alt-F4>", "<Control-q>"):
            w.bind(seq, lambda e: "break")
        return w

    def gui_handle(self, root, action, params):
        if action == "lock":
            if self.lock_win is None:
                self.prev_state = self.state
                self.state = "locked"
                w = self._fullscreen(root, "#0b1d3a")
                tk.Label(w, text="⬛", font=("Arial", 60), bg="#0b1d3a",
                         fg="#7aaaff").pack(pady=(150, 6))
                tk.Label(w, text="Экран заблокирован", font=("Arial", 30, "bold"),
                         bg="#0b1d3a", fg="#e8f0ff").pack()
                tk.Label(w, text="Преподаватель заблокировал этот компьютер",
                         font=("Arial", 14), bg="#0b1d3a", fg="#96aacd").pack(pady=8)
                self.lock_win = w
        elif action == "unlock":
            if self.lock_win is not None:
                self.lock_win.destroy()
                self.lock_win = None
            self.state = "demo" if self.demo_win else "normal"
        elif action == "message":
            self.prev_state = self.state
            self.state = "message"
            w = tk.Toplevel(root)
            w.title("Сообщение от преподавателя")
            w.configure(bg="#f5f7fb")
            w.attributes("-topmost", True)
            w.geometry("460x220+%d+%d" % (
                (w.winfo_screenwidth() - 460) // 2,
                (w.winfo_screenheight() - 220) // 2))
            tk.Label(w, text="Сообщение от преподавателя", font=("Arial", 12, "bold"),
                     bg="#4f8cff", fg="white").pack(fill="x")
            tk.Label(w, text=str(params.get("text", "")), wraplength=420,
                     font=("Arial", 13), bg="#f5f7fb", fg="#28304a").pack(
                         expand=True, padx=16, pady=12)

            def ok():
                w.destroy()
                self.msg_win = None
                self.state = "locked" if self.lock_win else (
                    "demo" if self.demo_win else "normal")
            tk.Button(w, text="ОК", command=ok, bg="#4f8cff", fg="white",
                      font=("Arial", 11, "bold"), width=10).pack(pady=(0, 14))
            self.msg_win = w
        elif action == "demo_start":
            if self.demo_win is None:
                self.prev_state = self.state
                self.state = "demo"
                w = self._fullscreen(root, "#10141f")
                self.demo_label = tk.Label(w, bg="#10141f")
                self.demo_label.pack(expand=True, fill="both")
                self.demo_win = w
        elif action == "demo_stop":
            if self.demo_win is not None:
                self.demo_win.destroy()
                self.demo_win = None
                self.demo_label = None
            self.state = "locked" if self.lock_win else "normal"
        elif action == "demo_frame" and self.demo_label is not None:
            try:
                sw = self.demo_win.winfo_screenwidth()
                sh = self.demo_win.winfo_screenheight()
                img = params.copy()
                img.thumbnail((sw, sh))
                self.demo_photo = ImageTk.PhotoImage(img)
                self.demo_label.configure(image=self.demo_photo)
            except Exception:
                pass

    # ---------------------- запуск -------------------------------------------
    def start(self):
        t = threading.Thread(target=lambda: asyncio.run(self.ws_loop()), daemon=True)
        t.start()
        print(f"[KlassCtl] агент «{self.name}» → {self.args.server}")
        if not GUI:
            print("[KlassCtl] tkinter недоступен: блокировка/сообщения работают "
                  "в текстовом режиме")
        self.gui_main()


if __name__ == "__main__":
    p = argparse.ArgumentParser(description="KlassCtl — агент ученического ПК")
    p.add_argument("--server", default="ws://127.0.0.1:8765",
                   help="адрес сервера, напр. ws://192.168.1.10:8765")
    p.add_argument("--name", default="", help="имя компьютера (по умолчанию hostname)")
    p.add_argument("--token", default="", help="общий секрет (как на сервере)")
    p.add_argument("--interval", type=float, default=2.0, help="период скриншотов, с")
    p.add_argument("--width", type=int, default=640, help="ширина скриншота, px")
    args = p.parse_args()
    Agent(args).start()
