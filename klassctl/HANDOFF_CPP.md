# HANDOFF_CPP.md — план и инструкция для агента: переписывание KlassCtl на C++ + GUI-установщик EXE

> **Это НОВЫЙ план работ** (продолжение проекта из `HANDOFF.md` — прочитай и его, там протокол и ловушки окружения).
> Пользователь попросил: «сделай полноценный GUI-установщик EXE, где можно выбрать
> пользователь (ученик) или учитель, и там разный код, и перепиши с питона на C++
> и полноценную структуру. Но сначала оставь описание для агента по тому, что собираешься сделать».
> Этот файл — и есть то описание. Статусы обновляются по мере выполнения.

## 1. Цель

Продукт для Windows из трёх нативных C++ компонентов + установщик:
1. **KlassCtl-Server.exe** — сервер учителя: HTTP + WebSocket, отдаёт веб-панель
   (существующий `static/index.html` без изменений!), полностью совместим с протоколом Python-версии.
2. **KlassCtl-Agent.exe** — агент ученика: скриншоты (GDI), блокировка/сообщения/демо
   (Win32-оверлеи), питание, запуск команд, автозапуск, переподключение.
3. **KlassCtl-Setup.exe** — GUI-установщик (Win32, тёмная тема как у панели):
   мастер с выбором роли **Ученик / Учитель**, у каждой роли свои файлы и настройки:
   - Ученик → распаковывает Agent.exe, пишет config.ini (адрес сервера, имя ПК, токен),
     добавляет в автозапуск (HKCU\...\Run), запускает агент.
   - Учитель → распаковывает Server.exe + panel.html, пишет config.ini (порт, токен),
     ярлык/запуск панели в браузере.
   Оба пейлоада вшиты в ресурсы установщика (RCDATA).

Python-версия остаётся в корне `klassctl/` как демо-стенд и эталон протокола
(демо-агенты на Pillow используются для тестов C++-сервера в Linux).

## 2. Структура (всё в `klassctl/cpp/`)

```
cpp/
  Makefile                 # server-linux (тесты), windows (кросс-сборка всех exe)
  build_windows.sh         # то же скриптом
  third_party/             # json.hpp (nlohmann), stb_image.h, stb_image_write.h
  src/common/              # base64.hpp, sha1.hpp, net.hpp (winsock/posix), ws.hpp (RFC6455)
  src/server/main.cpp      # кроссплатформенный сервер (Linux+Windows), панель вшита panel_html.h
  src/server/panel_html.h  # генерируется tools/embed_panel.py из ../static/index.html
  src/agent/main.cpp       # Windows-агент (GDI-захват, Win32-оверлеи, stb jpeg)
  src/installer/main.cpp   # Win32 GUI-мастер
  src/installer/app.rc     # ресурсы: пейлоады + манифест
  tools/embed_panel.py
  dist/                    # готовые KlassCtl-Setup.exe / -Agent.exe / -Server.exe
```

## 3. Технические решения

- **Без тяжёлых зависимостей**: WebSocket (RFC6455) написан вручную в `common/ws.hpp`
  (SHA1+base64 для handshake, маскирование клиентских фреймов, 16/64-битные длины, ping/pong/close).
  JSON — nlohmann single-header. JPEG — stb_image_write (агент), stb_image (декодер демо-кадра).
- **Сервер кроссплатформенный** → его можно полностью протестировать в этой песочнице на Linux
  с Python демо-агентами и playwright. Протокол 1-в-1 как в Python-сервере (см. HANDOFF.md §2):
  `/ws/agent`, `/ws/ui`, `GET /`, `/api/state`, `/api/frame/{id}`, `POST /api/command`,
  `/api/broadcast_frame`; сообщения hello/frame/state/ack/cmd/demo_frame; команды
  lock/unlock/message/open_url/run/demo_start/demo_stop/power_off/reboot/logoff/power_on/set_quality;
  состояния normal/locked/message/demo/off/rebooting/offline; Wake-on-LAN для офлайн-ПК с известным MAC.
- **Агент Windows**: захват GetDC(NULL)+StretchBlt в DIB заданной ширины → stbi_write_jpg;
  оверлеи — WS_POPUP topmost fullscreen окна с таймером удержания поверх; команды из WS-потока
  в GUI-поток через PostMessage(WM_APP+n); питание — shutdown.exe / ExitWindowsEx;
  MAC — GetAdaptersInfo; CPU — GetSystemTimes, RAM — GlobalMemoryStatusEx.
- **Установщик**: чистый Win32 (без Qt/MFC), кастомная тёмная отрисовка, страницы
  Приветствие → Роль (две карточки-радио) → Настройки+папка → Установка (прогресс) → Готово.
  Распаковка FindResource/LoadResource → fwrite. Автозапуск агента: RegSetValueEx HKCU Run.
- **Сборка Windows из Linux**: `x86_64-w64-mingw32-g++ -std=c++17 -O2 -static -municode -mwindows`
  (агент/установщик), сервер — консольный. Ресурсы: `x86_64-w64-mingw32-windres`.
  Статическая линковка (-static -static-libgcc -static-libstdc++), чтобы exe работал без DLL.
  Линки: ws2_32 gdi32 user32 shell32 iphlpapi advapi32 gdiplus(не нужен если stb) ole32.

## 4. План тестирования (что ОБЯЗАТЕЛЬНО сделать)

1. Linux-сборка сервера: `make -C cpp server-linux` → запустить на порту 8766.
2. Поднять Python демо-агентов против него:
   `python3 -c "import asyncio; from demo_agents import spawn_demo_agents; ..."` (порт 8766).
3. Смоук-тест из HANDOFF.md §7 (поменять порт на 8766) → TEST OK.
4. Playwright-скриншот панели с C++-сервера → визуально идентична.
5. Windows-сборка: `bash cpp/build_windows.sh` → все три exe собираются без ошибок;
   `file dist/*.exe` → PE32+ x86-64. Запустить exe здесь нельзя (нет Windows/wine) —
   честно написать пользователю, что Windows-часть проверена компиляцией, а серверный
   протокол — реальными тестами на Linux.
6. Установщик должен содержать ОБА пейлоада: проверить размер Setup.exe ≈ agent+server+panel.

## 5. Ловушки (дополнение к HANDOFF.md §6)

- mingw ставится `apt-get install -y g++-mingw-w64-x86-64` (тянет ~сотни МБ, таймаут 600+).
- `windres` требует, чтобы файлы пейлоадов существовали ДО компиляции ресурсов — порядок сборки:
  agent.exe → server.exe → embed_panel → app.rc → setup.exe.
- В .rc пути относительно каталога, откуда запускается windres (запускать из cpp/).
- `-municode` → точка входа wWinMain/wmain; строки Win32 — L"" (кириллица в UTF-16).
  Исходники в UTF-8; для кириллицы в узких строках Win32 использовать wchar-версии (DrawTextW и т.п.).
- nlohmann/json и stb качаются urllib'ом (curl нет): raw.githubusercontent.com.
- Сервер: не блокировать глобальный мьютекс во время send() в сокет (иначе дедлок при медленном клиенте);
  рассылка — собрать список получателей под мьютексом, слать вне его.
- WS-фреймы от браузера маскированы всегда; от Python websockets — тоже; сервер шлёт БЕЗ маски; агент — С маской.
- HTTP: читать тело по Content-Length; отвечать с Content-Type и Access-Control не нужен (тот же origin).
- Панель вшивается массивом байт (panel_html.h), не raw-строкой (в HTML есть кавычки/скобки).

## 6. Статус работ (обновлять!)

- [x] План написан (этот файл)
- [ ] third_party скачан, common-заголовки
- [ ] C++ сервер + Linux-тесты с демо-агентами
- [ ] Windows-агент (компиляция mingw)
- [ ] GUI-установщик с выбором роли (компиляция mingw, пейлоады вшиты)
- [ ] dist/*.exe готовы, README обновлён, результат показан пользователю

## 7. Что сказать пользователю в конце

По-русски, кратко: установщик KlassCtl-Setup.exe (скачивается из воркспейса, exe не превьюится),
внутри мастер Ученик/Учитель с разным кодом; вся система переписана на C++ (структура cpp/),
серверный протокол прогнан живыми тестами; Windows-бинарники собраны кросс-компиляцией и
проверены на уровне сборки — на реальной Windows протестировать отсюда нельзя.
