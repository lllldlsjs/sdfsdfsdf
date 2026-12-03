#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
KlassCtl — сервер (панель преподавателя). Аналог Veyon Server + Veyon Master.

Запуск:
    python3 server.py                 # обычный режим (агенты подключаются сами)
    python3 server.py --demo 12       # + 12 виртуальных ученических ПК для демонстрации
    python3 server.py --port 8765 --token SECRET
"""
import argparse
import asyncio
import base64
import json
import socket
import time
from contextlib import asynccontextmanager
from pathlib import Path

import uvicorn
from fastapi import FastAPI, WebSocket, WebSocketDisconnect, Request
from fastapi.responses import FileResponse, JSONResponse, Response

BASE = Path(__file__).resolve().parent

# ----------------------------- конфигурация ---------------------------------
HOST = "0.0.0.0"
PORT = 8765
TOKEN = ""
DEMO_N = 0

RU_ACTION = {
    "lock": "блокировка экрана",
    "unlock": "разблокировка экрана",
    "message": "сообщение",
    "open_url": "открытие URL",
    "run": "запуск команды",
    "demo_start": "демонстрация экрана преподавателя",
    "demo_stop": "остановка демонстрации",
    "power_off": "выключение",
    "reboot": "перезагрузка",
    "logoff": "выход из сеанса",
    "power_on": "включение",
    "set_quality": "настройка качества",
}

# ----------------------------- состояние ------------------------------------
AGENTS = {}          # name -> dict(ws, meta, frame bytes, state, last_seen...)
UIS = set()          # подключённые веб-панели
LOG = []             # журнал событий
BROADCASTING = False
LAST_BROADCAST = None  # последний кадр трансляции (bytes jpeg)


def log_event(text, level="info"):
    entry = {"t": time.strftime("%H:%M:%S"), "text": text, "level": level}
    LOG.append(entry)
    del LOG[:-300]
    broadcast_ui({"type": "log", "entry": entry})


def agent_meta(a):
    online = a["ws"] is not None and (time.time() - a["last_seen"] < 20)
    state = a["state"] if online else "offline"
    return {
        "id": a["name"], "name": a["name"], "user": a["user"], "os": a["os"],
        "ip": a["ip"], "state": state, "online": online,
        "cpu": a.get("cpu", 0), "ram": a.get("ram", 0),
        "has_mac": bool(a.get("mac")),
    }


def roster_msg():
    return {"type": "roster", "agents": [agent_meta(a) for a in AGENTS.values()]}


async def _safe_send(ws, data):
    try:
        await ws.send_text(data)
    except Exception:
        UIS.discard(ws)


def broadcast_ui(msg):
    if not UIS:
        return
    data = json.dumps(msg, ensure_ascii=False)
    for ws in list(UIS):
        asyncio.create_task(_safe_send(ws, data))


def send_wol(mac):
    """Wake-on-LAN: магический пакет на широковещательный адрес."""
    try:
        raw = bytes.fromhex(mac.replace(":", "").replace("-", "").replace(".", ""))
        if len(raw) != 6:
            return False
        magic = b"\xff" * 6 + raw * 16
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        s.sendto(magic, ("255.255.255.255", 9))
        s.close()
        return True
    except Exception:
        return False


async def push_broadcast_frame(img_b64):
    """Кадр экрана преподавателя -> всем агентам в режиме демонстрации."""
    global LAST_BROADCAST
    LAST_BROADCAST = img_b64
    payload = json.dumps({"type": "demo_frame", "img": img_b64})
    for a in AGENTS.values():
        if a["ws"] is not None and a["state"] == "demo":
            try:
                await a["ws"].send_text(payload)
            except Exception:
                pass


async def handle_command(targets, action, params):
    global BROADCASTING
    params = params or {}
    names = list(AGENTS.keys()) if targets == "all" else list(targets or [])
    if action == "demo_start":
        BROADCASTING = True
        broadcast_ui({"type": "broadcasting", "on": True})
    if action == "demo_stop":
        BROADCASTING = False
        broadcast_ui({"type": "broadcasting", "on": False})
    sent = 0
    for name in names:
        a = AGENTS.get(name)
        if a is None:
            continue
        label = RU_ACTION.get(action, action)
        if action == "power_on":
            if a["ws"] is not None:  # демо-ПК или агент, который ещё жив
                try:
                    await a["ws"].send_text(json.dumps(
                        {"type": "cmd", "action": action, "params": params}))
                    log_event(f"→ {name}: {label}")
                    sent += 1
                except Exception:
                    pass
            elif a.get("mac") and send_wol(a["mac"]):
                log_event(f"→ {name}: Wake-on-LAN пакет отправлен ({a['mac']})", "ok")
                sent += 1
            else:
                log_event(f"{name}: не в сети, MAC неизвестен — включение невозможно", "warn")
            continue
        if a["ws"] is None:
            if action != "set_quality":
                log_event(f"{name}: не в сети — команда «{label}» не доставлена", "warn")
            continue
        try:
            await a["ws"].send_text(json.dumps(
                {"type": "cmd", "action": action, "params": params}, ensure_ascii=False))
            if action != "set_quality":
                extra = ""
                if action == "message":
                    extra = f": «{str(params.get('text', ''))[:60]}»"
                elif action == "open_url":
                    extra = f": {str(params.get('url', ''))[:60]}"
                elif action == "run":
                    extra = f": {str(params.get('cmd', ''))[:60]}"
                log_event(f"→ {name}: {label}{extra}")
            sent += 1
        except Exception:
            log_event(f"{name}: ошибка отправки команды", "warn")
    return sent


# ----------------------------- фоновые задачи -------------------------------
async def sweeper():
    """Помечает зависшие соединения как офлайн."""
    while True:
        await asyncio.sleep(5)
        changed = False
        now = time.time()
        for a in AGENTS.values():
            if a["ws"] is not None and now - a["last_seen"] > 25:
                try:
                    await a["ws"].close()
                except Exception:
                    pass
                a["ws"] = None
                changed = True
                log_event(f"{a['name']}: соединение потеряно", "warn")
        if changed:
            broadcast_ui(roster_msg())


@asynccontextmanager
async def lifespan(app):
    tasks = [asyncio.create_task(sweeper())]
    if DEMO_N > 0:
        from demo_agents import spawn_demo_agents
        tasks += spawn_demo_agents(PORT, DEMO_N, TOKEN)
        log_event(f"Демо-режим: запускается {DEMO_N} виртуальных ПК", "ok")
    log_event(f"Сервер KlassCtl запущен на порту {PORT}", "ok")
    yield
    for t in tasks:
        t.cancel()


app = FastAPI(lifespan=lifespan)


# ----------------------------- WebSocket: агент -----------------------------
@app.websocket("/ws/agent")
async def agent_ws(ws: WebSocket):
    await ws.accept()
    a = None
    try:
        hello = json.loads(await asyncio.wait_for(ws.receive_text(), timeout=15))
        if hello.get("type") != "hello":
            await ws.close()
            return
        if TOKEN and hello.get("token") != TOKEN:
            log_event(f"Агент отклонён: неверный токен ({ws.client.host})", "warn")
            await ws.close(code=4001)
            return
        name = str(hello.get("name") or "PC")[:40]
        old = AGENTS.get(name)
        if old is not None and old["ws"] is not None and old["ws"] is not ws:
            # другое физическое устройство с тем же именем
            i = 2
            while f"{name}-{i}" in AGENTS:
                i += 1
            name = f"{name}-{i}"
        a = AGENTS.get(name) or {}
        a.update({
            "name": name, "ws": ws,
            "user": hello.get("user", "?"), "os": hello.get("os", "?"),
            "ip": hello.get("ip") or (ws.client.host if ws.client else "?"),
            "mac": hello.get("mac", ""), "state": "normal",
            "last_seen": time.time(), "frame": a.get("frame"),
            "cpu": 0, "ram": 0,
        })
        AGENTS[name] = a
        log_event(f"{name} подключился ({a['user']}, {a['os']}, {a['ip']})", "ok")
        broadcast_ui(roster_msg())

        while True:
            raw = await ws.receive_text()
            try:
                msg = json.loads(raw)
            except Exception:
                continue
            t = msg.get("type")
            a["last_seen"] = time.time()
            if t == "frame":
                try:
                    a["frame"] = base64.b64decode(msg["img"])
                except Exception:
                    continue
                broadcast_ui({"type": "frame", "id": name, "img": msg["img"],
                              "state": a["state"], "cpu": a.get("cpu", 0),
                              "ram": a.get("ram", 0)})
            elif t == "state":
                prev = a["state"]
                a["state"] = msg.get("state", prev)
                a["cpu"] = msg.get("cpu", a.get("cpu", 0))
                a["ram"] = msg.get("ram", a.get("ram", 0))
                if a["state"] != prev:
                    broadcast_ui(roster_msg())
                    if a["state"] == "demo" and LAST_BROADCAST:
                        try:
                            await ws.send_text(json.dumps(
                                {"type": "demo_frame", "img": LAST_BROADCAST}))
                        except Exception:
                            pass
            elif t == "ack":
                lvl = "ok" if msg.get("ok", True) else "warn"
                log_event(f"{name}: {msg.get('detail', '')}", lvl)
    except (WebSocketDisconnect, asyncio.TimeoutError):
        pass
    except Exception:
        import traceback
        traceback.print_exc()
    finally:
        if a is not None and a.get("ws") is ws:
            a["ws"] = None
            log_event(f"{a['name']} отключился", "warn")
            broadcast_ui(roster_msg())


# ----------------------------- WebSocket: панель ----------------------------
@app.websocket("/ws/ui")
async def ui_ws(ws: WebSocket):
    await ws.accept()
    UIS.add(ws)
    try:
        init = {"type": "init", "agents": [agent_meta(a) for a in AGENTS.values()],
                "log": LOG[-100:], "broadcasting": BROADCASTING, "demo": DEMO_N}
        await ws.send_text(json.dumps(init, ensure_ascii=False))
        # сразу отдаём последние кадры
        for a in AGENTS.values():
            if a.get("frame"):
                await ws.send_text(json.dumps({
                    "type": "frame", "id": a["name"],
                    "img": base64.b64encode(a["frame"]).decode(),
                    "state": agent_meta(a)["state"],
                    "cpu": a.get("cpu", 0), "ram": a.get("ram", 0)}))
        while True:
            raw = await ws.receive_text()
            try:
                msg = json.loads(raw)
            except Exception:
                continue
            if msg.get("type") == "command":
                await handle_command(msg.get("targets"), msg.get("action"),
                                     msg.get("params"))
            elif msg.get("type") == "broadcast_frame":
                await push_broadcast_frame(msg.get("img", ""))
    except (WebSocketDisconnect, Exception):
        pass
    finally:
        UIS.discard(ws)


# ----------------------------- REST (резервный режим) -----------------------
@app.get("/")
async def index():
    return FileResponse(BASE / "static" / "index.html")


@app.get("/api/state")
async def api_state():
    return JSONResponse({"agents": [agent_meta(a) for a in AGENTS.values()],
                         "log": LOG[-100:], "broadcasting": BROADCASTING,
                         "demo": DEMO_N})


@app.get("/api/frame/{name}")
async def api_frame(name: str):
    a = AGENTS.get(name)
    if not a or not a.get("frame"):
        return Response(status_code=404)
    return Response(content=a["frame"], media_type="image/jpeg",
                    headers={"Cache-Control": "no-store"})


@app.post("/api/command")
async def api_command(req: Request):
    body = await req.json()
    n = await handle_command(body.get("targets"), body.get("action"),
                             body.get("params"))
    return {"ok": True, "sent": n}


@app.post("/api/broadcast_frame")
async def api_broadcast_frame(req: Request):
    body = await req.json()
    await push_broadcast_frame(body.get("img", ""))
    return {"ok": True}


# ----------------------------- входная точка --------------------------------
if __name__ == "__main__":
    p = argparse.ArgumentParser(description="KlassCtl — сервер управления компьютерами класса")
    p.add_argument("--host", default="0.0.0.0")
    p.add_argument("--port", type=int, default=8765)
    p.add_argument("--demo", type=int, default=0, metavar="N",
                   help="запустить N виртуальных ученических ПК")
    p.add_argument("--token", default="", help="общий секрет для агентов")
    args = p.parse_args()
    HOST, PORT, TOKEN, DEMO_N = args.host, args.port, args.token, args.demo
    print(f"KlassCtl: панель преподавателя → http://localhost:{PORT}")
    if DEMO_N:
        print(f"Демо-режим: {DEMO_N} виртуальных ПК")
    uvicorn.run(app, host=HOST, port=PORT, log_level="warning", ws_max_size=16 * 2**20)
