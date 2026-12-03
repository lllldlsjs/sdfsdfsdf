# HANDOFF.md — инструкция для агента-продолжателя проекта KlassCtl

> **Читай этот файл целиком перед любыми действиями.** Здесь всё: что за проект,
> что уже сделано и проверено, что осталось, как запускать, ловушки окружения
> и готовые тесты. Проект почти готов — осталось немного (см. §4).

---

## 1. Задача и контекст

Пользователь (пишет по-русски, неформально, с опечатками — отвечай **по-русски**,
не придирайся к формулировкам, не задавай лишних вопросов) попросил:
**«Создай утилиту для управления компами по типу Veyon, проверь в интернете что это такое»**.

**Veyon** — open-source система управления компьютерами класса (veyon.io):
учитель видит экраны учеников сеткой, блокирует их, рассылает сообщения,
транслирует свой экран на ученические ПК, удалённо включает/выключает/перезагружает
машины (Wake-on-LAN), открывает сайты и программы. Источники:
https://docs.veyon.io/en/latest/admin/introduction.html , https://en.wikipedia.org/wiki/Veyon

Мы делаем **KlassCtl** — лёгкий аналог на Python: сервер с веб-панелью преподавателя
+ агент на ученический ПК + демо-режим с виртуальными учениками (чтобы всё можно
было посмотреть прямо в live-preview без реального класса).

## 2. Что уже построено (всё в папке `klassctl/`)

| Файл | Статус | Назначение |
|---|---|---|
| `server.py` | ✅ готов, протестирован | FastAPI+uvicorn: хаб WebSocket, раздача панели, REST-фолбэк, журнал, Wake-on-LAN, флаг `--demo N` |
| `demo_agents.py` | ✅ готов, протестирован | 12 виртуальных ПК: рисуют «скриншоты» через Pillow (браузер, код, реферат, игра, чат, видео, рабочий стол), выполняют все команды, оверлеи блокировки/сообщения/трансляции/перезагрузки |
| `agent.py` | ✅ написан, НЕ тестировался на реальном ПК с дисплеем | Настоящий агент (Windows/Linux/macOS): скриншоты (mss/ImageGrab), tkinter-оверлеи блокировки/сообщений/демо, питание, запуск команд, автопереподключение |
| `static/index.html` | ✅ готов, ПРОВЕРЕН скриншотами (playwright), JS-ошибок нет | Панель 2.0: bento-сетка, glassmorphism, тёмная тема, шрифт Inter встроен (base64 woff2, кириллица), SVG-иконки, мультивыделение ПК с плавающей панелью, тосты, журнал-drawer справа, часы, поиск по «/» |
| `requirements.txt` | ✅ | fastapi, uvicorn[standard], pillow, websockets |
| `requirements-agent.txt` | ✅ | websockets, pillow, mss, psutil (tkinter — системный) |
| `run_demo.sh` | ✅ | запуск демо одной командой |
| `assets/fonts/DejaVu*.ttf` | ✅ | шрифты с кириллицей для рендера демо-кадров (лежат в проекте, переживают снапшоты) |
| `assets/inter-*.woff2` | ✅ | исходники Inter (уже встроены в index.html как base64) |
| `README.md` | ✅ **готов** | возможности, быстрый старт, реальное развёртывание, systemd/Планировщик, безопасность, roadmap |

### Архитектура
```
[Браузер учителя] --WS /ws/ui--> [server.py :8765] <--WS /ws/agent-- [agent.py на ПК ученика]
        |                              |                             [demo_agents.py — виртуальные ПК,
        └--REST /api/* (фолбэк)--------┘                              подключаются к тому же /ws/agent]
```
- Сервер хранит: реестр агентов, последний JPEG-кадр каждого, журнал (300 записей), флаг трансляции.
- Кадры: агент шлёт JPEG base64 каждые ~2 с (640px, q62); сервер пушит всем панелям.
- Большой просмотр: панель шлёт команду `set_quality {width:1024, interval:0.7}` агенту, при закрытии возвращает `{width:640, interval:2}`.
- Трансляция: панель шлёт `broadcast_frame {img}` раз в секунду → сервер ретранслирует агентам в состоянии `demo`. В браузере пробует `getDisplayMedia`, при отказе рисует слайд на canvas (в sandbox-iframe отказ гарантирован — это нормально, слайд и задуман как фолбэк).
- `power_on`: если агент на связи — шлёт команду (демо-ПК «оживает»); если офлайн и известен MAC — сервер шлёт Wake-on-LAN magic packet (UDP broadcast :9).

### Протокол WS `/ws/agent` (JSON-текст)
Агент → сервер: `hello {name,user,os,ip,mac,token}` (первым сообщением, 15 с на отправку),
`frame {img: b64jpeg, w, h}`, `state {state, cpu, ram}`, `ack {ok, detail}`.
Сервер → агент: `cmd {action, params}`, `demo_frame {img}`.
Состояния: `normal | locked | message | demo | off | rebooting` (+ `offline` вычисляется сервером).
Команды (`action`): `lock, unlock, message{text}, open_url{url}, run{cmd}, demo_start, demo_stop,
power_off, reboot, logoff, power_on, set_quality{width,interval}`.

### Протокол WS `/ws/ui`
Сервер → панель: `init {agents, log, broadcasting, demo}`, `roster {agents}`,
`frame {id, img, state, cpu, ram}`, `log {entry:{t,text,level}}`, `broadcasting {on}`.
Панель → сервер: `command {targets: [имена] | "all", action, params}`, `broadcast_frame {img}`.

### REST (фолбэк, если WS недоступен)
`GET /` панель · `GET /api/state` реестр+журнал+demo · `GET /api/frame/{name}` JPEG ·
`POST /api/command` · `POST /api/broadcast_frame`.
Панель сама переключается на опрос раз в 2 с, если WS не открылся, и переподключает WS каждые 4 с.

## 3. Текущее состояние и что проверено

- **Сервер запущен** через `start_process` (имя «KlassCtl — панель преподавателя»), порт **8765**,
  команда `python3 -u server.py --demo 12 --port 8765`, cwd `klassctl`. Live-preview должен быть виден пользователю.
  Если процесс мёртв — перезапусти (§5).
- Протестировано скриптом (всё прошло): 12 демо-агентов онлайн; `GET /api/frame/PC-04` отдаёт валидный JPEG;
  `lock` → состояние `locked` + ack в журнале; `message` → оверлей; `power_off` → `off`;
  `demo_start` на всех → `demo`; `demo_stop`/`unlock`/`power_on` → возврат в `normal`; ~47 кадров за 6 с.
- Визуально проверены демо-кадры (контактный лист `_preview_frames.png`): кириллица рендерится,
  все 7 «приложений» и оверлеи выглядят хорошо.
- **Исправленные баги (не верни их обратно!):**
  1. Starlette новых версий: у WebSocket **нет `__aiter__`** → в server.py везде `while True: raw = await ws.receive_text()`, НЕ `async for raw in ws`.
  2. Выключенный (`off`) демо-ПК игнорирует все команды кроме `power_on`/`set_quality`; `rebooting` — кроме `set_quality` (фикс в начале `DemoAgent.handle_cmd`). Фикс применён, сервер перезапущен с ним, 12 агентов онлайн — проверено.
  3. В демо-кадрах нет эмодзи-глифов (шрифт DejaVu их не содержит) — замок и «стрелка отправки» нарисованы примитивами.

## 4. Что осталось сделать

**Основное DONE** (интерфейс 2.0 проверен скриншотами: главный вид, hover, мультивыделение,
большой просмотр, блокировка всех + журнал, трансляция — всё работает, JS-ошибок нет;
README написан; мусор удалён). Осталось только:

1. Убедиться, что сервер запущен с актуальным кодом (§5) и 12 агентов онлайн.
2. **Показать результат пользователю**: `present_file` на `klassctl/README.md`,
   в ответе кратко по-русски: что построено, что умеет, как запустить у себя, live-preview.
3. Опционально (если пользователь попросит): roadmap-фичи (удалённое управление мышью/клавиатурой,
   комнаты/группы, TLS+авторизация, показ экрана ученика классу), установка агента как службы.

**Для визуальной проверки** установлен playwright + chromium headless (НЕ переживает снапшоты;
 переустановка: `python3 -m pip install --break-system-packages playwright && python3 -m playwright install --with-deps chromium`).
 Пример: `p.chromium.launch() → new_page(viewport 1440x900) → goto http://127.0.0.1:8765 → wait 4.5s → screenshot`.
 Тренды-2026, которым следует интерфейс: bento-сетки, dark mode по умолчанию, glassmorphism, микроанимации.

## 5. Как запускать и перезапускать

```
start_process:
  command: python3 -u server.py --demo 12 --port 8765
  cwd:     klassctl
  name:    KlassCtl — панель преподавателя
```
- Слушает `0.0.0.0:8765` → live-preview проксируется платформой (https://8765-{sandboxId}.e2b.app).
- Остановить: `stop_process` по process_id из прошлого запуска (если неизвестен — просто запусти новый;
  если порт занят, старый процесс ещё жив — найди его через `get_process_output` или убей: `pkill -f "server.py --demo"`).
- Проверка живости: `python3 -c "import urllib.request,json; print(json.loads(urllib.request.urlopen('http://127.0.0.1:8765/api/state').read())['agents'][0])"`
- Без демо: `python3 server.py --port 8765 [--token СЕКРЕТ]`.
- Реальный агент локально: `python3 agent.py --server ws://127.0.0.1:8765` (в песочнице без дисплея
  он шлёт заглушку «no display access» — это нормально, так и задумано).

### Если зависимости пропали (новый сеанс / снапшот восстановлен)
Установленные пакеты НЕ переживают снапшоты. Восстановление (проверено в этом окружении):
```bash
apt-get update && apt-get install -y -qq python3-pip fonts-dejavu-core
python3 -m pip install --break-system-packages --root-user-action=ignore fastapi "uvicorn[standard]" pillow websockets
```
(изначально pip не было вообще; `ensurepip` на Debian сломан; ставили через apt. Флаг
`--break-system-packages` обязателен — PEP 668. Шрифты для проекта уже лежат в `klassctl/assets/fonts/`,
системные шрифты не обязательны.)

## 6. Ловушки окружения (ВАЖНО, на них уже наступали)

1. **Пути.** Bash работает с cwd = корень воркспейса (реальный путь вида `/tmp/arena/tenants/.../workspace`).
   Файловые инструменты (`write_file`/`read_file`/`edit_file`/`present_file`) мапят `/home/user/...` и `~/...`
   на ТОТ ЖЕ корень. **Но литеральный `/home/user` внутри bash — ДРУГАЯ папка** (там остался мусорный
   `klassctl/` только со шрифтами — не используй его!). Правило: в bash — только относительные пути
   (`cd klassctl`), в файловых инструментах — `klassctl/...` или `/home/user/klassctl/...`.
2. **iframe-preview — sandbox без сети и без модалок.** `alert/prompt/confirm` заблокированы
   (молча возвращают null/false) → в панели ВСЕ диалоги кастомные (`askText`/`askConfirm` в index.html).
   Внешние CDN/шрифты/картинки не грузятся → всё инлайн, системные шрифты. `getDisplayMedia` в iframe
   отклоняется → фолбэк-слайд на canvas (уже реализован). Скачивание снимка может блокироваться — не критично.
3. **Starlette WebSocket без `__aiter__`** — только `await ws.receive_text()` в цикле (уже исправлено).
4. **Тесты WS-потока:** кадры идут непрерывно (~6 сообщений/с от 12 агентов), поэтому
   «ждать таймаут тишины» = вечный цикл. Собирай сообщения по дедлайну `time.time()+N` (пример в §7).
5. **Нет curl/wget** — используй `python3 + urllib.request`.
6. **stdout буферизуется** — запускай python с `-u` в тестах и сервере, иначе при таймауте вывод теряется.
7. Процесс `start_process` переживает ходы разговора; остановка ответа пользователем его НЕ убивает.
8. Эмодзи в Pillow-рендере не поддерживаются DejaVu — рисуй примитивами. В браузере эмодзи можно.

## 7. Готовый смоук-тест (запускать из cwd воркспейса; сервер должен работать)

```bash
cd klassctl && timeout 45 python3 -u - <<'EOF'
import asyncio, json, urllib.request, time
def get(u): return urllib.request.urlopen("http://127.0.0.1:8765"+u, timeout=8).read()
async def t():
    import websockets
    async with websockets.connect("ws://127.0.0.1:8765/ws/ui", max_size=16*2**20) as ws:
        await ws.recv()
        async def cmd(t,a,p={}): await ws.send(json.dumps({"type":"command","targets":t,"action":a,"params":p}))
        async def collect(sec):
            end=time.time()+sec; states={}; n=0
            while time.time()<end:
                try: m=json.loads(await asyncio.wait_for(ws.recv(), max(0.1,end-time.time())))
                except asyncio.TimeoutError: break
                if m["type"]=="frame": states[m["id"]]=m["state"]; n+=1
            return states,n
        await cmd(["PC-04"],"lock"); await cmd(["PC-11"],"power_off")
        await cmd(["PC-01"],"message",{"text":"Открой учебник на странице 42"})
        s,n = await collect(6)
        assert n>20, "мало кадров"
        assert s.get("PC-04")=="locked", s
        d={a["name"]:a["state"] for a in json.loads(get("/api/state"))["agents"]}
        assert d["PC-11"]=="off", d
        await cmd(["PC-04"],"unlock"); await cmd(["PC-11"],"power_on")
        s,n = await collect(5)
        d={a["name"]:a["state"] for a in json.loads(get("/api/state"))["agents"]}
        assert d["PC-04"]=="normal" and d["PC-11"]=="normal", d
asyncio.run(t())
print("TEST OK")
EOF
```
Ожидаемо: `TEST OK`. Журнал сервера смотреть через `GET /api/state` → `log` (или `get_process_output`).

## 8.Known limitations (честно, для README и ответов пользователю)

- Это **рабочий прототип**, не продакшен: без TLS, авторизация агентов — общий токен (опционален),
  панель без пароля. Только доверенная локальная сеть.
- Блокировка агента — fullscreen-topmost tkinter-окно: Alt+Tab/Ctrl+Alt+Del/переключение VT не блокирует
  (в Veyon глубже). Для киоск-режима нужны ОС-средства.
- Нет удалённого управления мышью/клавиатурой (remote control) — только просмотр. Это главный пункт roadmap.
- `run` выполняет произвольные команды shell — так задумано (админ-инструмент), но опасно; в UI есть confirm.
- Демо-«скриншоты» рисуются Pillow, это не настоящие ОС — так пользователь может потрогать все функции без класса.
- Один «кабинет» (все агенты в одной сетке), групп/комнат нет.

## 9. Стиль и договорённости

- Весь UI и общение с пользователем — **на русском**. Код-комментарии тоже по-русски.
- Панель: тёмная тема (CSS-переменные в `:root` index.html), акцент `#4f8cff`, без внешних зависимостей, один файл.
- Не усложняй: FastAPI + чистый JS, без сборщиков/фреймворков.
- Пользователь торопится и пишет капсом с опечатками — не переспрашивай очевидное, делай и показывай результат.
- В конце обязательно `present_file` главного deliverable и короткое резюме с тем, как запустить у себя.

---
**Кратко: проект ГОТОВ. Перезапусти сервер с актуальным кодом → прогони смоук-тест (§7) → покажи пользователю README и live-preview. Удачи!**
