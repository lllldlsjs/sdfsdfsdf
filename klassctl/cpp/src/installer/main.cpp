// KlassCtl — GUI-установщик (Windows). Мастер с выбором роли: Ученик / Учитель.
// Пейлоады (Agent.exe, Server.exe, panel.html) вшиты как RCDATA (см. app.rc).
#include <windows.h>
#include <shlwapi.h>
#include <string>
#include <vector>
#include "resource.h"

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "comdlg32.lib")

static const wchar_t* kClass = L"KlassCtlSetup";
static HINSTANCE g_inst = nullptr;

// ----------------------------- тёмная палитра -------------------------------
static const COLORREF BG      = RGB(16, 18, 27);
static const COLORREF CARD    = RGB(28, 32, 46);
static const COLORREF CARDSEL = RGB(38, 52, 86);
static const COLORREF ACCENT  = RGB(79, 140, 255);
static const COLORREF TXT     = RGB(226, 232, 240);
static const COLORREF TXTDIM  = RGB(140, 150, 172);

static HFONT fTitle, fText, fSmall;
static int   g_page = 0;          // 0 приветствие, 1 роль, 2 настройки, 3 установка, 4 готово
static bool  g_role_student = true;
static RECT  g_cardStudent{}, g_cardTeacher{};
static HWND  hEditServer, hEditPort, hEditToken, hEditFolder, hProgress, hStatus;
static std::wstring g_folder = L"C:\\Program Files\\KlassCtl";

// ----------------------------- ресурсы --------------------------------------
static std::vector<char> load_resource(int id) {
    HRSRC r = FindResourceW(g_inst, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return {};
    HGLOBAL h = LoadResource(g_inst, r);
    DWORD sz = SizeofResource(g_inst, r);
    const char* p = (const char*)LockResource(h);
    return std::vector<char>(p, p + sz);
}
static bool write_file(const std::wstring& path, const std::vector<char>& data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0; BOOL ok = WriteFile(f, data.data(), (DWORD)data.size(), &w, nullptr);
    CloseHandle(f);
    return ok && w == data.size();
}

// ----------------------------- утилиты --------------------------------------
static void utf16le_from_utf8(const std::string& s, std::wstring& w) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    w.resize(n ? n - 1 : 0);
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
}
static std::string edit_utf8(HWND e) {
    wchar_t buf[512]; GetWindowTextW(e, buf, 512);
    int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 1 ? n - 1 : 0, 0);
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, buf, -1, &s[0], n, nullptr, nullptr);
    return s;
}
static void set_edit_utf8(HWND e, const char* s) {
    std::wstring w; utf16le_from_utf8(s, w); SetWindowTextW(e, w.c_str());
}

// ----------------------------- отрисовка ------------------------------------
static void fill(HDC dc, RECT r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b); }
static void round(HDC dc, RECT r, COLORREF c, int rad = 12) {
    HBRUSH b = CreateSolidBrush(c); SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad); DeleteObject(b);
}
static void text(HDC dc, int x, int y, const wchar_t* s, HFONT f, COLORREF c) {
    SetTextColor(dc, c); SetBkMode(dc, TRANSPARENT); SelectObject(dc, f);
    TextOutW(dc, x, y, s, lstrlenW(s));
}
static void text_in(HDC dc, RECT r, const wchar_t* s, HFONT f, COLORREF c, UINT fmt) {
    SetTextColor(dc, c); SetBkMode(dc, TRANSPARENT); SelectObject(dc, f);
    DrawTextW(dc, s, -1, &r, fmt);
}

static void paint(HWND h) {
    PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
    RECT cr; GetClientRect(h, &cr);
    fill(dc, cr, BG);
    int W = cr.right, cx = W / 2;

    // кнопка «Далее»/«Назад»
    auto button = [&](RECT r, const wchar_t* s, bool primary) {
        round(dc, r, primary ? ACCENT : CARD, 16);
        text_in(dc, r, s, fText, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    switch (g_page) {
    case 0: {
        text_in(dc, { 0, 90, W, 160 }, L"KlassCtl", fTitle, ACCENT, DT_CENTER | DT_SINGLELINE);
        text_in(dc, { 0, 170, W, 210 }, L"Управление компьютерами класса", fText, TXT, DT_CENTER | DT_SINGLELINE);
        text_in(dc, { 0, 230, W, 330 },
            L"Система просмотра экранов, блокировки, сообщений и демонстрации\n"
            L"для школьных кабинетов. Аналог Veyon, полностью на C++.\n\n"
            L"Нажмите «Далее», чтобы начать установку", fSmall, TXTDIM, DT_CENTER | DT_WORDBREAK);
        break; }
    case 1: {
        text_in(dc, { 0, 40, W, 80 }, L"Выберите роль", fTitle, TXT, DT_CENTER | DT_SINGLELINE);
        int cw = 300, chh = 210, gap = 30;
        g_cardStudent = { cx - cw - gap / 2, 110, cx - gap / 2, 110 + chh };
        g_cardTeacher = { cx + gap / 2,      110, cx + cw + gap / 2, 110 + chh };
        round(dc, g_cardStudent, g_role_student ? CARDSEL : CARD);
        round(dc, g_cardTeacher, !g_role_student ? CARDSEL : CARD);
        if (g_role_student) FrameRect(dc, &g_cardStudent, CreatePen(PS_SOLID, 2, ACCENT)) /* leak-tolerant */;
        else FrameRect(dc, &g_cardTeacher, CreatePen(PS_SOLID, 2, ACCENT));
        text(dc, g_cardStudent.left + 24, g_cardStudent.top + 20, L"Ученик", fTitle, TXT);
        text_in(dc, { g_cardStudent.left + 24, g_cardStudent.top + 70, g_cardStudent.right - 24, g_cardStudent.bottom - 20 },
            L"Агент для ПК ученика:\nотправляет экран преподавателю,\nполучает блокировку и сообщения,\nавтозапуск при входе в Windows",
            fSmall, TXTDIM, DT_WORDBREAK);
        text(dc, g_cardTeacher.left + 24, g_cardTeacher.top + 20, L"Учитель", fTitle, TXT);
        text_in(dc, { g_cardTeacher.left + 24, g_cardTeacher.top + 70, g_cardTeacher.right - 24, g_cardTeacher.bottom - 20 },
            L"Сервер с веб-панелью:\nсетка экранов всех учеников,\nблокировка, трансляция, питание,\nжурнал событий",
            fSmall, TXTDIM, DT_WORDBREAK);
        break; }
    case 2: {
        text_in(dc, { 0, 30, W, 70 }, g_role_student ? L"Подключение к серверу" : L"Параметры сервера",
                fTitle, TXT, DT_CENTER | DT_SINGLELINE);
        break; }
    case 3: {
        text_in(dc, { 0, 60, W, 100 }, L"Установка...", fTitle, TXT, DT_CENTER | DT_SINGLELINE);
        break; }
    case 4: {
        text_in(dc, { 0, 90, W, 150 }, L"Готово!", fTitle, RGB(80, 200, 120), DT_CENTER | DT_SINGLELINE);
        std::wstring s = g_role_student
            ? L"Агент установлен и запущен.\nОн подключится к серверу автоматически."
            : L"Сервер установлен.\nЯрлык «KlassCtl — панель» на рабочем столе.\nПанель откроется в браузере после запуска сервера.";
        text_in(dc, { 0, 190, W, 320 }, s.c_str(), fText, TXTDIM, DT_CENTER | DT_WORDBREAK);
        break; }
    }
    if (g_page != 3) {
        RECT next{ W - 160, cr.bottom - 60, W - 30, cr.bottom - 22 };
        button(next, g_page == 4 ? L"Закрыть" : L"Далее >", true);
        if (g_page == 1 || g_page == 2) {
            RECT back{ 30, cr.bottom - 60, 130, cr.bottom - 22 };
            button(back, L"< Назад", false);
        }
    }
    EndPaint(h, &ps);
}

// ----------------------------- создание контролов страницы 2 ----------------
static void build_settings_page(HWND h) {
    DestroyWindow(hEditServer); DestroyWindow(hEditPort); DestroyWindow(hEditToken); DestroyWindow(hEditFolder);
    RECT cr; GetClientRect(h, &cr);
    int lx = 60, ex = 220, ew = cr.right - ex - 40, row = 110;
    struct Item { const wchar_t* label; const wchar_t* defval; HWND* store; };
    std::vector<Item> items;
    if (g_role_student)
        items = { {L"Адрес сервера:", L"192.168.1.10", &hEditServer},
                  {L"Порт:", L"8765", &hEditPort},
                  {L"Токен (если задан):", L"", &hEditToken},
                  {L"Папка:", L"C:\\Program Files\\KlassCtl", &hEditFolder} };
    else
        items = { {L"Порт сервера:", L"8765", &hEditPort},
                  {L"Токен (пусто = без пароля):", L"", &hEditToken},
                  {L"Папка:", L"C:\\Program Files\\KlassCtl", &hEditFolder} };
    for (size_t i = 0; i < items.size(); ++i) {
        // метки рисуем на WM_PAINT? проще — статические окна
        HWND st = CreateWindowExW(0, L"STATIC", items[i].label, WS_CHILD | WS_VISIBLE | SS_LEFT,
                                  lx, row + (int)i * 52 + 6, 160, 24, h, nullptr, g_inst, nullptr);
        SendMessageW(st, WM_SETFONT, (WPARAM)fText, TRUE);
        *items[i].store = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", items[i].defval,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
            ex, row + (int)i * 52, ew, 28, h, nullptr, g_inst, nullptr);
        SendMessageW(*items[i].store, WM_SETFONT, (WPARAM)fText, TRUE);
    }
    InvalidateRect(h, nullptr, TRUE);
}

// ----------------------------- установка ------------------------------------
static volatile bool g_install_done = false, g_install_ok = false;
static std::wstring last_err;

static void install_worker(void* arg) {
    HWND h = (HWND)arg;
    auto step = [&](int pct, const wchar_t* s) {
        SendMessageW(hProgress, PBM_SETPOS, pct, 0);
        SetWindowTextW(hStatus, s);
        Sleep(250);
    };
    bool ok = true;
    // папка
    SHCreateDirectoryExW(nullptr, g_folder.c_str(), nullptr);
    step(15, L"Создание папки программы");
    std::wstring ini = g_folder + L"\\config.ini";
    if (g_role_student) {
        std::string host = edit_utf8(hEditServer), port = edit_utf8(hEditPort), tok = edit_utf8(hEditToken);
        std::string folderA; { int n = WideCharToMultiByte(CP_UTF8, 0, g_folder.c_str(), -1, nullptr, 0, nullptr, nullptr);
                               folderA.resize(n); WideCharToMultiByte(CP_UTF8, 0, g_folder.c_str(), -1, &folderA[0], n, nullptr, nullptr); }
        std::string cfg = "[server]\nhost=" + host + "\nport=" + port + "\ntoken=" + tok + "\nname=\npath=" + folderA + "\n";
        step(45, L"Копирование KlassCtl-Agent.exe");
        ok = write_file(g_folder + L"\\KlassCtl-Agent.exe", load_resource(IDR_AGENT));
        if (ok) { last_err = L"config.ini"; ok = write_file(ini, std::vector<char>(cfg.begin(), cfg.end())); }
        if (ok) {
            step(70, L"Добавление в автозапуск");
            HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                                      0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
                std::wstring exe = g_folder + L"\\KlassCtl-Agent.exe";
                RegSetValueExW(k, L"KlassCtlAgent", 0, REG_SZ, (const BYTE*)exe.c_str(),
                               (DWORD)((exe.size() + 1) * sizeof(wchar_t)));
                RegCloseKey(k);
            }
            step(85, L"Запуск агента");
            ShellExecuteW(nullptr, L"open", (g_folder + L"\\KlassCtl-Agent.exe").c_str(), nullptr,
                          g_folder.c_str(), SW_SHOWNORMAL);
        }
    } else {
        std::string port = edit_utf8(hEditPort), tok = edit_utf8(hEditToken);
        std::string cfg = "[server]\nport=" + port + "\ntoken=" + tok + "\n";
        step(40, L"Копирование KlassCtl-Server.exe");
        ok = write_file(g_folder + L"\\KlassCtl-Server.exe", load_resource(IDR_SERVER));
        if (ok) { step(55, L"Копирование panel.html");
                   ok = write_file(g_folder + L"\\panel.html", load_resource(IDR_PANEL)); }
        if (ok) last_err = L"config.ini",
                   ok = write_file(ini, std::vector<char>(cfg.begin(), cfg.end()));
        if (ok) {
            step(75, L"Ярлык на рабочем столе");
            wchar_t desk[MAX_PATH]; SHGetSpecialFolderPathW(nullptr, desk, CSIDL_DESKTOPDIRECTORY, FALSE);
            std::wstring lnk = std::wstring(desk) + L"\\KlassCtl — панель учителя.url";
            std::string url = "[InternetShortcut]\r\nURL=http://localhost:" + port + "/\r\nIconIndex=0\r\n";
            ok = write_file(lnk, std::vector<char>(url.begin(), url.end()));
        }
        if (ok) {
            step(90, L"Запуск сервера");
            STARTUPINFOW si{ sizeof si }; PROCESS_INFORMATION pi{};
            std::wstring cmd = L"\"" + g_folder + L"\\KlassCtl-Server.exe\" --port " + [&]{
                std::wstring w; utf16le_from_utf8(port, w); return w; }();
            if (tok.empty()) cmd += L"";
            else { std::wstring w; utf16le_from_utf8(" --token " + tok, w); cmd += w; }
            std::vector<wchar_t> mut(cmd.begin(), cmd.end()); mut.push_back(0);
            if (CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE, 0, nullptr,
                               g_folder.c_str(), &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
        }
    }
    g_install_ok = ok;
    g_install_done = true;
    PostMessageW(h, WM_APP + 10, 0, 0);
}

// ----------------------------- wndproc --------------------------------------
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        hProgress = CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | PBS_SMOOTH,
                                    60, 160, 500, 24, h, nullptr, g_inst, nullptr);
        hStatus = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_LEFT, 60, 200, 500, 24, h, nullptr, g_inst, nullptr);
        hEditServer = hEditPort = hEditToken = hEditFolder = nullptr;
        break; }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w; SetTextColor(dc, TXT); SetBkColor(dc, BG);
        static HBRUSH bgb = nullptr; if (!bgb) bgb = CreateSolidBrush(BG);
        return (LRESULT)bgb; }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(h); return 0;
    case WM_SIZE:
        if (hProgress) MoveWindow(hProgress, 60, 160, LOWORD(l) - 120, 24, TRUE);
        if (hStatus) MoveWindow(hStatus, 60, 200, LOWORD(l) - 120, 24, TRUE);
        return 0;
    case WM_LBUTTONDBLCLK: case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(l), y = GET_Y_LPARAM(l);
        RECT cr; GetClientRect(h, &cr);
        auto in = [&](RECT r) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; };
        if (g_page == 1) {
            if (in(g_cardStudent)) { g_role_student = true; InvalidateRect(h, nullptr, TRUE); }
            else if (in(g_cardTeacher)) { g_role_student = false; InvalidateRect(h, nullptr, TRUE); }
        }
        RECT next{ cr.right - 160, cr.bottom - 60, cr.right - 30, cr.bottom - 22 };
        RECT back{ 30, cr.bottom - 60, 130, cr.bottom - 22 };
        if (g_page != 3 && in(next)) {
            if (g_page == 4) { PostMessageW(h, WM_CLOSE, 0, 0); return 0; }
            if (g_page == 1) { ShowWindow(hProgress, SW_HIDE); ShowWindow(hStatus, SW_HIDE);
                               build_settings_page(h); }
            g_page++;
            if (g_page == 2) {}
            if (g_page == 3) { // запуск установки
                wchar_t fb[512]; GetWindowTextW(hEditFolder, fb, 512); g_folder = fb;
                ShowWindow(hEditServer, SW_HIDE); ShowWindow(hEditPort, SW_HIDE);
                ShowWindow(hEditToken, SW_HIDE); ShowWindow(hEditFolder, SW_HIDE);
                for (HWND c : {hEditServer, hEditPort, hEditToken, hEditFolder}) {
                    HWND nxt = GetWindow(c, GW_HWNDNEXT); (void)nxt; }
                // скрыть подписи
                EnumChildWindows(h, [](HWND c, LPARAM lp) -> BOOL {
                    wchar_t cls[16]; GetClassNameW(c, cls, 16);
                    if (!lstrcmpW(cls, L"STATIC")) ShowWindow(c, (BOOL)lp);
                    return TRUE; }, (LPARAM)SW_HIDE);
                ShowWindow(hProgress, SW_SHOW); SendMessageW(hProgress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
                SendMessageW(hProgress, PBM_SETPOS, 5, 0);
                ShowWindow(hStatus, SW_SHOW); SetWindowTextW(hStatus, L"Подготовка...");
                InvalidateRect(h, nullptr, TRUE);
                _beginthreadex(nullptr, 0, [](void* a) -> unsigned { install_worker(a); return 0; }, (void*)h, 0, nullptr);
            }
            InvalidateRect(h, nullptr, TRUE);
        } else if ((g_page == 1 || g_page == 2) && in(back)) {
            if (g_page == 2) {
                for (HWND c : {hEditServer, hEditPort, hEditToken, hEditFolder}) if (c) ShowWindow(c, SW_HIDE);
                EnumChildWindows(h, [](HWND c, LPARAM lp) -> BOOL {
                    wchar_t cls[16]; GetClassNameW(c, cls, 16);
                    if (!lstrcmpW(cls, L"STATIC")) ShowWindow(c, (BOOL)lp);
                    return TRUE; }, (LPARAM)SW_SHOW);
            }
            g_page--; InvalidateRect(h, nullptr, TRUE);
        }
        return 0; }
    case WM_APP + 10: { // установка завершена
        g_page = 4;
        SetWindowTextW(hStatus, g_install_ok ? L"Успешно завершено" : (L"Ошибка: " + last_err).c_str());
        InvalidateRect(h, nullptr, TRUE);
        return 0; }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    g_inst = inst;
    fTitle = CreateFontW(-30, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    fText  = CreateFontW(-17, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    fSmall = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass; wc.hbrBackground = nullptr;
    RegisterClassW(&wc);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int ww = 700, wh = 560;
    HWND h = CreateWindowExW(0, kClass, L"KlassCtl Setup", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                             (sw - ww) / 2, (sh - wh) / 2, ww, wh, nullptr, nullptr, inst, nullptr);
    ShowWindow(h, SW_SHOW); UpdateWindow(h);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}
