// KlassCtl — сервер учителя на C++ (Windows/Linux).
// Протокол полностью совместим с Python-версией и панелью static/index.html.
#include "../common/ws.hpp"
#include "../../third_party/json.hpp"
#include "panel_html.h"
#include <map>
#include <deque>
#include <thread>
#include <memory>
#include <atomic>
#include <chrono>
#include <cstdio>

using json = nlohmann::json;
using WSPtr = std::shared_ptr<WS>;

struct AgentRec {
    std::string name, user, os, ip, mac, state = "normal";
    std::string frame;               // JPEG bytes
    double last_seen = 0;
    int cpu = 0, ram = 0;
    WSPtr ws;
};

static std::map<std::string, AgentRec> g_agents;
static std::mutex g_mtx;
static std::vector<WSPtr> g_uis;
static std::mutex g_ui_mtx;
static std::deque<json> g_log;
static std::atomic<bool> g_broadcasting{false};
static std::string g_last_broadcast;
static std::string g_token;

static double now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static std::string timestr() {
    time_t t = time(nullptr); struct tm lt;
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    char b[16]; strftime(b, sizeof b, "%H:%M:%S", &lt); return b;
}
static void broadcast_ui(const json& m) {
    std::string data = m.dump();
    std::vector<WSPtr> uis;
    { std::lock_guard<std::mutex> lk(g_ui_mtx); uis = g_uis; }
    for (auto& w : uis) w->send_text(data);
}
static void log_event(const std::string& text, const std::string& level = "info") {
    json e = {{"t", timestr()}, {"text", text}, {"level", level}};
    { std::lock_guard<std::mutex> lk(g_mtx); g_log.push_back(e); if (g_log.size() > 300) g_log.pop_front(); }
    broadcast_ui({{"type", "log"}, {"entry", e}});
}
static json agent_meta(const AgentRec& a) {
    bool online = a.ws && (now() - a.last_seen < 20);
    return {{"id", a.name}, {"name", a.name}, {"user", a.user}, {"os", a.os}, {"ip", a.ip},
            {"state", online ? a.state : "offline"}, {"online", online},
            {"cpu", a.cpu}, {"ram", a.ram}, {"has_mac", !a.mac.empty()}};
}
static json roster_json() {
    json arr = json::array();
    for (auto& kv : g_agents) arr.push_back(agent_meta(kv.second));
    return arr;
}
static void send_roster() {
    json r; { std::lock_guard<std::mutex> lk(g_mtx); r = roster_json(); }
    broadcast_ui({{"type", "roster"}, {"agents", r}});
}
static bool send_wol(const std::string& mac) {
    std::string hex;
    for (char c : mac) if (isxdigit((unsigned char)c)) hex.push_back(c);
    if (hex.size() != 12) return false;
    uint8_t raw[6];
    for (int i = 0; i < 6; ++i) raw[i] = (uint8_t)strtoul(hex.substr(i * 2, 2).c_str(), nullptr, 16);
    uint8_t magic[102]; memset(magic, 0xFF, 6);
    for (int i = 0; i < 16; ++i) memcpy(magic + 6 + i * 6, raw, 6);
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCK) return false;
    int one = 1; setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&one, sizeof one);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(9);
    a.sin_addr.s_addr = INADDR_BROADCAST;
    int r = sendto(s, (const char*)magic, sizeof magic, 0, (sockaddr*)&a, sizeof a);
    sock_close(s);
    return r > 0;
}
static const std::map<std::string, std::string> RU_ACTION = {
    {"lock", "блокировка экрана"}, {"unlock", "разблокировка экрана"}, {"message", "сообщение"},
    {"open_url", "открытие URL"}, {"run", "запуск команды"},
    {"demo_start", "демонстрация экрана преподавателя"}, {"demo_stop", "остановка демонстрации"},
    {"power_off", "выключение"}, {"reboot", "перезагрузка"}, {"logoff", "выход из сеанса"},
    {"power_on", "включение"}, {"set_quality", "настройка качества"},
};
static void push_broadcast_frame(const std::string& img) {
    std::vector<WSPtr> targets;
    { std::lock_guard<std::mutex> lk(g_mtx);
      g_last_broadcast = img;
      for (auto& kv : g_agents) if (kv.second.ws && kv.second.state == "demo") targets.push_back(kv.second.ws); }
    std::string m = json({{"type", "demo_frame"}, {"img", img}}).dump();
    for (auto& w : targets) w->send_text(m);
}
static int handle_command(const json& targets, const std::string& action, const json& params) {
    if (action == "demo_start") { g_broadcasting = true; broadcast_ui({{"type", "broadcasting"}, {"on", true}}); }
    if (action == "demo_stop")  { g_broadcasting = false; broadcast_ui({{"type", "broadcasting"}, {"on", false}}); }
    std::vector<std::string> names;
    { std::lock_guard<std::mutex> lk(g_mtx);
      if (targets.is_string() && targets.get<std::string>() == "all")
          for (auto& kv : g_agents) names.push_back(kv.first);
      else if (targets.is_array())
          for (auto& t : targets) names.push_back(t.get<std::string>()); }
    auto it = RU_ACTION.find(action);
    std::string label = it != RU_ACTION.end() ? it->second : action;
    int sent = 0;
    for (auto& name : names) {
        WSPtr ws; std::string mac, state;
        { std::lock_guard<std::mutex> lk(g_mtx);
          auto a = g_agents.find(name); if (a == g_agents.end()) continue;
          ws = a->second.ws; mac = a->second.mac; state = a->second.state; }
        if (action == "power_on") {
            if (ws) {
                if (ws->send_text(json({{"type", "cmd"}, {"action", action}, {"params", params}}).dump())) {
                    log_event("→ " + name + ": " + label); sent++;
                }
            } else if (!mac.empty() && send_wol(mac)) {
                log_event("→ " + name + ": Wake-on-LAN пакет отправлен (" + mac + ")", "ok"); sent++;
            } else log_event(name + ": не в сети, MAC неизвестен — включение невозможно", "warn");
            continue;
        }
        if (!ws) {
            if (action != "set_quality") log_event(name + ": не в сети — команда «" + label + "» не доставлена", "warn");
            continue;
        }
        if (ws->send_text(json({{"type", "cmd"}, {"action", action}, {"params", params}}).dump())) {
            if (action != "set_quality") {
                std::string extra;
                if (action == "message") extra = ": «" + params.value("text", "").substr(0, 60) + "»";
                else if (action == "open_url") extra = ": " + params.value("url", "").substr(0, 60);
                else if (action == "run") extra = ": " + params.value("cmd", "").substr(0, 60);
                log_event("→ " + name + ": " + label + extra);
            }
            sent++;
        }
    }
    return sent;
}

// ---------------- агент ----------------
static void agent_thread(WSPtr w) {
    std::string raw, name;
    if (!w->recv_msg(raw)) return;
    json hello;
    try { hello = json::parse(raw); } catch (...) { return; }
    if (hello.value("type", "") != "hello") return;
    if (!g_token.empty() && hello.value("token", "") != g_token) {
        log_event("Агент отклонён: неверный токен", "warn"); w->send_close(); return;
    }
    name = hello.value("name", "PC").substr(0, 40);
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        auto old = g_agents.find(name);
        if (old != g_agents.end() && old->second.ws && old->second.ws != w) {
            int i = 2; while (g_agents.count(name + "-" + std::to_string(i))) i++;
            name = name + "-" + std::to_string(i);
        }
        AgentRec& a = g_agents[name];
        a.name = name; a.user = hello.value("user", "?"); a.os = hello.value("os", "?");
        a.ip = hello.value("ip", "?"); a.mac = hello.value("mac", "");
        a.state = "normal"; a.last_seen = now(); a.ws = w;
    }
    { AgentRec a; { std::lock_guard<std::mutex> lk(g_mtx); a = g_agents[name]; }
      log_event(name + " подключился (" + a.user + ", " + a.os + ", " + a.ip + ")", "ok"); }
    send_roster();

    while (w->recv_msg(raw)) {
        json m; try { m = json::parse(raw); } catch (...) { continue; }
        std::string t = m.value("type", "");
        bool changed = false, has_ack = false, ack_ok = true;
        std::string ack_log, demo_push;
        {
        std::lock_guard<std::mutex> lk(g_mtx);
        auto it = g_agents.find(name); if (it == g_agents.end()) break;
        AgentRec& a = it->second;
        a.last_seen = now();
        if (t == "frame") {
            std::string img = m.value("img", "");
            a.frame = b64_decode(img);
            json fm = {{"type", "frame"}, {"id", name}, {"img", img},
                       {"state", a.state}, {"cpu", a.cpu}, {"ram", a.ram}};
            g_mtx.unlock(); broadcast_ui(fm); g_mtx.lock();
        } else if (t == "state") {
            std::string prev = a.state;
            a.state = m.value("state", prev);
            a.cpu = m.value("cpu", a.cpu); a.ram = m.value("ram", a.ram);
            if (a.state != prev) {
                // пересылать roster только при реальной смене состояния (без флэпа off/rebooting)
                auto eff = [](const std::string& s) { return s == "off" || s == "rebooting" ? "offline" : s; };
                changed = eff(a.state) != eff(prev);
                if (a.state == "demo" && !g_last_broadcast.empty())
                    demo_push = g_last_broadcast;
            }
        } else if (t == "ack") {
            ack_log = m.value("detail", "");
            ack_ok = m.value("ok", true); has_ack = true;
        }
        } // lock_guard
        if (changed) send_roster();
        if (!demo_push.empty()) w->send_text(json({{"type", "demo_frame"}, {"img", demo_push}}).dump());
        if (has_ack) log_event(name + ": " + ack_log, ack_ok ? "ok" : "warn");
    }
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        auto it = g_agents.find(name);
        if (it != g_agents.end() && it->second.ws == w) it->second.ws.reset();
    }
    log_event(name + " отключился", "warn");
    send_roster();
}

// ---------------- панель ----------------
static void ui_thread(WSPtr w) {
    {
        json init;
        { std::lock_guard<std::mutex> lk(g_mtx);
          init = {{"type", "init"}, {"agents", roster_json()}, {"broadcasting", g_broadcasting.load()}, {"demo", 0}};
          json lg = json::array();
          size_t skip = g_log.size() > 100 ? g_log.size() - 100 : 0;
          for (size_t i = skip; i < g_log.size(); ++i) lg.push_back(g_log[i]);
          init["log"] = lg; }
        w->send_text(init.dump());
        std::vector<std::pair<std::string, std::string>> frames;
        { std::lock_guard<std::mutex> lk(g_mtx);
          for (auto& kv : g_agents) if (!kv.second.frame.empty())
              frames.push_back({kv.first, b64_encode(kv.second.frame)}); }
        for (auto& f : frames)
            w->send_text(json({{"type", "frame"}, {"id", f.first}, {"img", f.second}}).dump());
    }
    { std::lock_guard<std::mutex> lk(g_ui_mtx); g_uis.push_back(w); }
    std::string raw;
    while (w->recv_msg(raw)) {
        json m; try { m = json::parse(raw); } catch (...) { continue; }
        std::string t = m.value("type", "");
        if (t == "command")
            handle_command(m.value("targets", json::array()), m.value("action", ""), m.value("params", json::object()));
        else if (t == "broadcast_frame")
            push_broadcast_frame(m.value("img", ""));
    }
    std::lock_guard<std::mutex> lk(g_ui_mtx);
    g_uis.erase(std::remove(g_uis.begin(), g_uis.end(), w), g_uis.end());
}

// ---------------- HTTP ----------------
static void http_respond(sock_t s, int code, const std::string& ctype, const std::string& body,
                         const std::string& extra = "") {
    const char* st = code == 200 ? "OK" : code == 404 ? "Not Found" : "Bad Request";
    std::string h = "HTTP/1.1 " + std::to_string(code) + " " + st + "\r\nContent-Type: " + ctype +
        "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n" + extra + "\r\n";
    send_all(s, h.data(), h.size());
    send_all(s, body.data(), body.size());
}
static void http_handle(sock_t s, const std::string& req) {
    size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) { http_respond(s, 400, "text/plain", "bad"); return; }
    std::string method = req.substr(0, sp1), path = req.substr(sp1 + 1, sp2 - sp1 - 1);
    size_t q = path.find('?'); if (q != std::string::npos) path = path.substr(0, q);
    if (method == "GET" && (path == "/" || path == "/index.html")) {
        http_respond(s, 200, "text/html; charset=utf-8", std::string((const char*)PANEL, PANEL_LEN));
    } else if (method == "GET" && path == "/api/state") {
        json out;
        { std::lock_guard<std::mutex> lk(g_mtx);
          out = {{"agents", roster_json()}, {"broadcasting", g_broadcasting.load()}, {"demo", 0}};
          json lg = json::array();
          size_t skip = g_log.size() > 100 ? g_log.size() - 100 : 0;
          for (size_t i = skip; i < g_log.size(); ++i) lg.push_back(g_log[i]);
          out["log"] = lg; }
        http_respond(s, 200, "application/json", out.dump());
    } else if (method == "GET" && path.rfind("/api/frame/", 0) == 0) {
        std::string name = path.substr(11), frame;
        { std::lock_guard<std::mutex> lk(g_mtx);
          auto a = g_agents.find(name); if (a != g_agents.end()) frame = a->second.frame; }
        if (frame.empty()) http_respond(s, 404, "text/plain", "no frame");
        else http_respond(s, 200, "image/jpeg", frame, "Cache-Control: no-store\r\n");
    } else if (method == "POST") {
        int len = atoi(header_value(req, "content-length").c_str());
        std::string body;
        while ((int)body.size() < len && len < 64 * 1024 * 1024) {
            char tmp[65536]; int r = recv(s, tmp, std::min((int)sizeof tmp, len - (int)body.size()), 0);
            if (r <= 0) break; body.append(tmp, (size_t)r);
        }
        json m; try { m = json::parse(body); } catch (...) { http_respond(s, 400, "text/plain", "bad json"); return; }
        if (path == "/api/command") {
            int n = handle_command(m.value("targets", json::array()), m.value("action", ""), m.value("params", json::object()));
            http_respond(s, 200, "application/json", json({{"ok", true}, {"sent", n}}).dump());
        } else if (path == "/api/broadcast_frame") {
            push_broadcast_frame(m.value("img", ""));
            http_respond(s, 200, "application/json", "{\"ok\":true}");
        } else http_respond(s, 404, "text/plain", "not found");
    } else http_respond(s, 404, "text/plain", "not found");
}

static void sweeper() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        bool changed = false;
        std::vector<WSPtr> kill;
        { std::lock_guard<std::mutex> lk(g_mtx);
          for (auto& kv : g_agents) {
              if (kv.second.ws && now() - kv.second.last_seen > 25) {
                  kill.push_back(kv.second.ws); kv.second.ws.reset(); changed = true;
              } } }
        for (auto& w : kill) w->shutdown();
        if (changed) { log_event("Соединение потеряно (таймаут)", "warn"); send_roster(); }
    }
}

int main(int argc, char** argv) {
    int port = 8765;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--port" && i + 1 < argc) port = atoi(argv[++i]);
        else if (a == "--token" && i + 1 < argc) g_token = argv[++i];
    }
    net_init();
    sock_t ls = tcp_listen(port);
    if (ls == INVALID_SOCK) { fprintf(stderr, "Не удалось занять порт %d\n", port); return 1; }
    printf("KlassCtl C++ server: http://localhost:%d\n", port);
    std::thread(sweeper).detach();
    for (;;) {
        sockaddr_in ca{};
#ifdef _WIN32
        int cl = sizeof ca;
#else
        socklen_t cl = sizeof ca;
#endif
        sock_t cs = accept(ls, (sockaddr*)&ca, &cl);
        if (cs == INVALID_SOCK) continue;
        int one = 1; setsockopt(cs, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
        std::string req;
        if (!read_headers(cs, req)) { sock_close(cs); continue; }
        size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
        std::string path = sp1 != std::string::npos && sp2 != std::string::npos
                           ? req.substr(sp1 + 1, sp2 - sp1 - 1) : "";
        if (path.rfind("/ws/", 0) == 0) {
            auto w = std::make_shared<WS>(); w->s = cs;
            if (!ws_accept(*w, req)) { sock_close(cs); continue; }
            if (path == "/ws/agent") std::thread(agent_thread, w).detach();
            else if (path == "/ws/ui") std::thread(ui_thread, w).detach();
            else sock_close(cs);
        } else {
            http_handle(cs, req);
            sock_close(cs);
        }
    }
    return 0;
}
