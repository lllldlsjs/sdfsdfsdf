// KlassCtl — агент ученика (Windows). Скриншоты GDI, Win32-оверлеи, питание, команды.
// Протокол совместим с server.py / cpp сервером: hello/frame/state/ack <- -> cmd/demo_frame.
#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstdarg>

#include "../../third_party/json.hpp"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../third_party/stb_image_write.h"
#define STB_IMAGE_IMPLEMENTATION
#include "../../third_party/stb_image.h"
#include "../common/ws.hpp"

using json = nlohmann::json;

static const wchar_t* kWndClass = L"KlassCtlAgent";
static HWND      g_hwnd = nullptr;
static HFONT     g_font = nullptr, g_fontBig = nullptr;
static WS        g_ws;
static std::mutex g_send_mtx;
static std::atomic<bool> g_connected{false};

// состояние: normal | locked | message | demo | off | rebooting
static std::atomic<int>  g_state{0};           // индекс в kStates
static const char*       kStates[] = {"normal","locked","message","demo","off","rebooting"};
static std::wstring      g_msg_text;           // текст сообщения для оверлея
static std::mutex        g_msg_mtx;
static std::string g_demo_jpeg;                 // кадр демонстрации (JPEG bytes)
static std::mutex        g_demo_mtx;
static std::atomic<int>  g_img_w{640};         // ширина скриншота (set_quality)
static std::atomic<double> g_interval{2.0};    // период отправки кадра

static void logline(const char* fmt, ...) {
    char buf[512]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    printf("%s\n", buf); fflush(stdout);
}

static std::string utf8_to_s(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring s_to_utf8w(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// ----------------------------- инфо о машине --------------------------------
static std::string local_ip() {
    char h[256] = {}; gethostname(h, sizeof h - 1);
    addrinfo hints{}; hints.ai_family = AF_INET; addrinfo* r = nullptr;
    std::string ip = "127.0.0.1";
    if (getaddrinfo(h, nullptr, &hints, &r) == 0 && r) {
        ip = inet_ntoa(((sockaddr_in*)r->ai_addr)->sin_addr); freeaddrinfo(r);
    }
    return ip;
}
static std::string mac_addr() {
    ULONG size = 0; GetAdaptersInfo(nullptr, &size);
    std::vector<char> buf(size ? size : 1);
    PIP_ADAPTER_INFO ai = (PIP_ADAPTER_INFO)buf.data();
    if (GetAdaptersInfo(ai, &size) == ERROR_SUCCESS)
        for (auto* p = ai; p; p = p->Next)
            if (p->Type == MIB_IF_TYPE_ETHERNET || p->Type == 71 /*IEEE80211*/) {
                char s[32]; sprintf(s, "%02X:%02X:%02X:%02X:%02X:%02X",
                    p->Address[0], p->Address[1], p->Address[2], p->Address[3], p->Address[4], p->Address[5]);
                return s;
            }
    return "";
}
// ----------------------------- скриншот -------------------------------------
// true + данные RGB, false при отсутствии сеанса/десктопа
static bool grab_screen(int want_w, std::vector<uint8_t>& rgb, int& ow, int& oh) {
    HDC hdc = GetDC(NULL);
    if (!hdc) return false;
    int sw = GetSystemMetrics(SM_CXVIRTUALSCREEN), sh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int sx = GetSystemMetrics(SM_XVIRTUALSCREEN),  sy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (sw <= 0 || sh <= 0) { ReleaseDC(NULL, hdc); return false; }
    int dw = want_w, dh = (int)(want_w * (double)sh / sw);
    HDC mem = CreateCompatibleDC(hdc);
    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = dw; bi.bmiHeader.biHeight = -dh;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 24; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool ok = false;
    if (mem && dib) {
        HBITMAP old = (HBITMAP)SelectObject(mem, dib);
        SetStretchBltMode(mem, HALFTONE);
        if (StretchBlt(mem, 0, 0, dw, dh, hdc, sx, sy, sw, sh, SRCCOPY | CAPTUREBLT)) {
            rgb.assign((uint8_t*)bits, (uint8_t*)bits + (size_t)dw * dh * 3);
            // BGR -> RGB
            for (size_t i = 0; i < rgb.size(); i += 3) std::swap(rgb[i], rgb[i + 2]);
            ow = dw; oh = dh; ok = true;
        }
        SelectObject(mem, old);
    }
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
    ReleaseDC(NULL, hdc);
    return ok;
}

// ----------------------------- команды --------------------------------------
static void send_cmd_result(bool ok, const std::string& detail) {
    std::lock_guard<std::mutex> lk(g_send_mtx);
    std::string m = json({{"type","ack"},{"ok",ok},{"detail",detail}}).dump();
    g_ws.send_text(m);
}
static void open_url(const std::string& url) {
    std::wstring u = s_to_utf8w(url);
    ShellExecuteW(nullptr, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}
static void run_cmd(const std::string& cmd) {
    STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
    std::wstring line = L"cmd.exe /C ";
    // cmd.exe ожидает OEM/ANSI — конвертим UTF-8 -> ACP
    int wa = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, nullptr, 0);
    std::wstring wc(wa, 0); MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, &wc[0], wa);
    line += wc;
    std::vector<wchar_t> mut(line.begin(), line.end()); mut.push_back(0);
    if (CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
}
static void do_power_off()  { system("shutdown /s /t 3 /f"); }
static void do_reboot()     { system("shutdown /r /t 3 /f"); }
static void do_logoff()     { ExitWindowsEx(EWX_LOGOFF | EWX_FORCE, 0); }

// ----------------------------- GUI-поток ------------------------------------
#define WM_APP_CONNECT   (WM_APP + 1)
#define WM_APP_LOCK      (WM_APP + 2)
#define WM_APP_UNLOCK    (WM_APP + 3)
#define WM_APP_MESSAGE   (WM_APP + 4)
#define WM_APP_DEMO_ON   (WM_APP + 5)
#define WM_APP_DEMO_OFF  (WM_APP + 6)
#define WM_APP_REBOOTING (WM_APP + 7)
#define WM_APP_TICK      (WM_APP + 8)

static RECT full_virtual_desktop() {
    RECT r{ GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
            GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
            GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
    return r;
}
static void apply_window_style() {
    if (!g_hwnd) return;
    int st = g_state.load();
    bool overlay = st == 1 || st == 2 || st == 3 || st == 5; // locked/message/demo/rebooting
    LONG ex = GetWindowLong(g_hwnd, GWL_EXSTYLE);
    if (overlay) {
        SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        ShowWindow(g_hwnd, SW_SHOW);
        SetForegroundWindow(g_hwnd);
    } else {
        ShowWindow(g_hwnd, SW_HIDE);
    }
    (void)ex;
}
static void draw_centered(HDC dc, const RECT& rc, const wchar_t* s, HFONT f, COLORREF c, int dy = 0) {
    SetTextColor(dc, c); SetBkMode(dc, TRANSPARENT);
    HFONT old = (HFONT)SelectObject(dc, f);
    RECT r = rc; r.top += dy; DrawTextW(dc, s, -1, &r, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
    int h = r.bottom - r.top; r.top = rc.top + (rc.bottom - rc.top) / 2 - h / 2 + dy;
    r.bottom = r.top + h; DrawTextW(dc, s, -1, &r, DT_CENTER | DT_WORDBREAK);
    SelectObject(dc, old);
}
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_TIMER: { // удержание поверх + перерисовка демо-кадра
        int st = g_state.load();
        if (st == 1 || st == 2 || st == 3 || st == 5) {
            SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc = full_virtual_desktop(); // окно POPUP на весь вирт. десктоп: экранные координаты == клиентские
        int st = g_state.load();
        HBRUSH bg = CreateSolidBrush(RGB(10, 12, 20));
        FillRect(dc, &rc, bg); DeleteObject(bg);
        if (st == 1) {
            draw_centered(dc, rc, L"Экран заблокирован преподавателем", g_fontBig, RGB(120, 160, 255));
            draw_centered(dc, rc, L"KlassCtl", g_font, RGB(90, 100, 130), 70);
        } else if (st == 2) {
            std::wstring msg; { std::lock_guard<std::mutex> lk(g_msg_mtx); msg = g_msg_text; }
            draw_centered(dc, rc, L"Сообщение от преподавателя", g_font, RGB(120, 160, 255), -60);
            draw_centered(dc, rc, msg.c_str(), g_fontBig, RGB(235, 238, 248), 20);
        } else if (st == 3) {
            std::string jpg; { std::lock_guard<std::mutex> lk(g_demo_mtx); jpg = g_demo_jpeg; }
            if (!jpg.empty()) {
                int iw, ih, ch; unsigned char* px = stbi_load_from_memory(
                    (const unsigned char*)jpg.data(), (int)jpg.size(), &iw, &ih, &ch, 3);
                if (px) {
                    BITMAPINFO bi{}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                    bi.bmiHeader.biWidth = iw; bi.bmiHeader.biHeight = -ih;
                    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 24; bi.bmiHeader.biCompression = BI_RGB;
                    StretchDIBits(dc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                                  0, 0, iw, ih, px, &bi, DIB_RGB_COLORS, SRCCOPY);
                    stbi_image_free(px);
                }
            } else draw_centered(dc, rc, L"Демонстрация экрана преподавателя", g_fontBig, RGB(120, 160, 255));
            draw_centered(dc, rc, L"Демонстрация экрана преподавателя", g_font, RGB(200, 210, 235),
                          -(rc.bottom - rc.top) / 2 + 24);
        } else if (st == 5) {
            draw_centered(dc, rc, L"Перезагрузка...", g_fontBig, RGB(235, 238, 248));
        }
        EndPaint(h, &ps);
        return 0; }
    case WM_APP_LOCK:     g_state = 1; apply_window_style(); return 0;
    case WM_APP_UNLOCK:   g_state = 0; apply_window_style(); return 0;
    case WM_APP_MESSAGE:  g_state = 2; apply_window_style(); return 0;
    case WM_APP_DEMO_ON:  g_state = 3; apply_window_style(); return 0;
    case WM_APP_DEMO_OFF: g_state = 0; apply_window_style(); return 0;
    case WM_APP_REBOOTING:g_state = 5; apply_window_style(); return 0;
    case WM_CLOSE: return 0; // игнорируем закрытие
    }
    return DefWindowProc(h, m, w, l);
}

// ----------------------------- сетевой поток --------------------------------
static std::string g_server_host = "127.0.0.1";
static int         g_server_port = 8765;
static std::string g_token;
static std::string g_pc_name;

static void handle_cmd(const json& m) {
    std::string a = m.value("action", "");
    json p = m.value("params", json::object());
    int st = g_state.load();
    if (st == 4 /*off*/) { send_cmd_result(false, "ПК выключен"); return; }
    if (a == "lock")       { PostMessage(g_hwnd, WM_APP_LOCK, 0, 0); send_cmd_result(true, "Экран заблокирован"); }
    else if (a == "unlock"){ PostMessage(g_hwnd, WM_APP_UNLOCK, 0, 0); send_cmd_result(true, "Экран разблокирован"); }
    else if (a == "message") {
        std::lock_guard<std::mutex> lk(g_msg_mtx); g_msg_text = s_to_utf8w(p.value("text", ""));
        PostMessage(g_hwnd, WM_APP_MESSAGE, 0, 0);
        send_cmd_result(true, "Сообщение показано");
    }
    else if (a == "demo_start") { PostMessage(g_hwnd, WM_APP_DEMO_ON, 0, 0); send_cmd_result(true, "Демонстрация запущена"); }
    else if (a == "demo_stop")  { PostMessage(g_hwnd, WM_APP_DEMO_OFF, 0, 0); send_cmd_result(true, "Демонстрация остановлена"); }
    else if (a == "open_url")   { open_url(p.value("url", "https://example.com")); send_cmd_result(true, "Открыт URL"); }
    else if (a == "run")        { run_cmd(p.value("cmd", "")); send_cmd_result(true, "Команда запущена"); }
    else if (a == "power_off")  { send_cmd_result(true, "Выключение"); do_power_off(); }
    else if (a == "reboot")     { PostMessage(g_hwnd, WM_APP_REBOOTING, 0, 0); send_cmd_result(true, "Перезагрузка"); do_reboot(); }
    else if (a == "logoff")     { send_cmd_result(true, "Выход из сеанса"); do_logoff(); }
    else if (a == "power_on")   { send_cmd_result(true, "Уже включён"); }
    else if (a == "set_quality"){ g_img_w = std::max(320, std::min(1280, (int)p.value("width", 640)));
                                  g_interval = std::max(0.3, p.value("interval", 2.0)); }
}

static void net_thread() {
    while (true) {
        if (!g_connected) {
            if (ws_connect(g_ws, g_server_host, g_server_port, "/ws/agent")) {
                g_connected = true;
                char cn[MAX_COMPUTERNAME_LENGTH + 1] = {}; DWORD sz = sizeof cn; GetComputerNameA(cn, &sz);
                std::string name = g_pc_name.empty() ? cn : g_pc_name;
                json hello = {{"type","hello"},{"name",name},{"user",utf8_to_s([]{
                        char u[256]={}; DWORD n=sizeof u; GetUserNameA(u,&n); return s_to_utf8w(u);}())},
                    {"os","Windows"},{"ip",local_ip()},{"mac",mac_addr()},{"token",g_token}};
                { std::lock_guard<std::mutex> lk(g_send_mtx); g_ws.send_text(hello.dump()); }
                logline("Подключено к %s:%d", g_server_host.c_str(), g_server_port);
            }
        }
        if (g_connected) {
            std::string raw;
            if (!g_ws.recv_msg(raw)) {
                logline("Соединение потеряно, переподключение...");
                g_ws.shutdown(); g_ws.buf.clear(); g_connected = false;
                continue;
            }
            json m; try { m = json::parse(raw); } catch (...) { continue; }
            if (m.value("type", "") == "cmd") handle_cmd(m);
            else if (m.value("type", "") == "demo_frame") {
                std::string jpegb = b64_decode(m.value("img", ""));
                std::lock_guard<std::mutex> lk(g_demo_mtx);
                g_demo_jpeg.swap(jpegb);
            }
        } else {
            Sleep(3000);
        }
    }
}

// ----------------------------- config.ini -----------------------------------
struct Config { std::string host = "192.168.1.10", token, pc_name; int port = 8765; };
static Config read_config() {
    Config c; char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = strrchr(path, '\\'); if (slash) strcpy(slash + 1, "config.ini");
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return c;
    char val[512];
    auto get = [&](const char* key) -> std::string {
        val[0] = 0; GetPrivateProfileStringA("server", key, "", val, sizeof val, path); return val; };
    std::string h = get("host"); if (!h.empty()) c.host = h;
    std::string p = get("port"); if (!p.empty()) c.port = atoi(p.c_str());
    c.token = get("token"); c.pc_name = get("name");
    return c;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    AllocConsole(); freopen("CONOUT$", "w", stdout);
    net_init();
    Config cfg = read_config();
    g_server_host = cfg.host; g_server_port = cfg.port; g_token = cfg.token; g_pc_name = cfg.pc_name;

    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.lpszClassName = kWndClass;
    RegisterClassW(&wc);
    RECT r = full_virtual_desktop();
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kWndClass, L"KlassCtl",
                             WS_POPUP, r.left, r.top, r.right - r.left, r.bottom - r.top,
                             nullptr, nullptr, inst, nullptr);
    g_font = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                         0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fontBig = CreateFontW(-30, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET,
                            0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    ShowWindow(g_hwnd, SW_HIDE);
    SetTimer(g_hwnd, 1, 250, nullptr);

    std::thread(net_thread).detach();

    // поток отправки кадров
    std::thread([] {
        std::vector<uint8_t> jpg;
        while (true) {
            double iv = g_interval.load();
            Sleep((DWORD)(iv * 1000));
            if (!g_connected) continue;
            int st = g_state.load();
            if (st == 4) continue; // off — не шлём кадры
            std::vector<uint8_t> rgb; int ow = 0, oh = 0;
            if (grab_screen(g_img_w.load(), rgb, ow, oh)) {
                jpg.clear();
                // запись во временный файл и чтение (просто и надёжно)
                char tmp[MAX_PATH]; GetTempPathA(MAX_PATH, tmp);
                strcat(tmp, "klassctl_shot.jpg");
                if (stbi_write_jpg(tmp, ow, oh, 3, rgb.data(), 62)) {
                    FILE* f = fopen(tmp, "rb");
                    if (f) { fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
                             jpg.resize(sz); fread(jpg.data(), 1, sz, f); fclose(f); }
                    DeleteFileA(tmp);
                }
            }
            if (jpg.empty()) continue;
            json fr = {{"type","frame"},{"img",b64_encode(jpg.data(), jpg.size())},{"w",ow},{"h",oh}};
            std::lock_guard<std::mutex> lk(g_send_mtx);
            if (!g_ws.send_text(fr.dump())) continue;
            // state+метрики
            FILETIME idle, kern, user; static FILETIME pIdle{}, pKern{}, pUser{};
            int cpu = 0;
            if (GetSystemTimes(&idle, &kern, &user)) {
                auto d = [](FILETIME a, FILETIME b) {
                    ULONGLONG xa = ((ULONGLONG)a.dwHighDateTime << 32) | a.dwLowDateTime;
                    ULONGLONG xb = ((ULONGLONG)b.dwHighDateTime << 32) | b.dwLowDateTime;
                    return xa > xb ? xa - xb : 0; };
                ULONGLONG di = d(idle, pIdle), dk = d(kern, pKern), du = d(user, pUser);
                ULONGLONG tot = di + dk + du;
                if (tot > 0 && pIdle.dwLowDateTime) cpu = (int)(100.0 * (tot - di) / tot);
                pIdle = idle; pKern = kern; pUser = user;
            }
            MEMORYSTATUSEX ms{sizeof ms}; int ram = 0;
            if (GlobalMemoryStatusEx(&ms)) ram = (int)ms.dwMemoryLoad;
            json stm = {{"type","state"},{"state",kStates[g_state.load()]},{"cpu",cpu},{"ram",ram}};
            g_ws.send_text(stm.dump());
        }
    }).detach();

    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessage(&msg); }
    return 0;
}

#else
// не-Windows: агент собирается только под Windows (mingw)
int main() { puts("KlassCtl Agent is Windows-only; build with mingw (see build_windows.sh)"); return 1; }
#endif
