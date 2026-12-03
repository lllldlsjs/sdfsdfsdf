#!/usr/bin/env bash
# KlassCtl — запуск демо: сервер + 12 виртуальных ученических ПК
cd "$(dirname "$0")"
python3 -c "import fastapi, uvicorn, PIL, websockets" 2>/dev/null || \
  python3 -m pip install -r requirements.txt
exec python3 server.py --demo 12 --port "${PORT:-8765}" "$@"
