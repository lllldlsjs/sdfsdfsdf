#pragma once
// KlassCtl — минимальный WebSocket (RFC6455): клиент и сервер, текстовые фреймы
#include "net.hpp"
#include "sha1.hpp"
#include "base64.hpp"
#include <mutex>
#include <cstdlib>
#include <ctime>

struct WS {
    sock_t s = INVALID_SOCK;
    bool client = false;
    std::string buf, frag;
    std::mutex smtx;

    bool send_frame(uint8_t op, const std::string& payload) {
        std::lock_guard<std::mutex> lk(smtx);
        if (s == INVALID_SOCK) return false;
        std::string f; f.push_back((char)(0x80 | op));
        size_t n = payload.size();
        uint8_t mb = client ? 0x80 : 0;
        if (n < 126) f.push_back((char)(mb | n));
        else if (n < 65536) { f.push_back((char)(mb | 126)); f.push_back((char)(n >> 8)); f.push_back((char)n); }
        else { f.push_back((char)(mb | 127)); for (int i = 7; i >= 0; --i) f.push_back((char)(n >> (8 * i))); }
        if (client) {
            uint8_t mask[4];
            for (auto& b : mask) b = (uint8_t)(rand() & 0xFF);
            f.append((const char*)mask, 4);
            size_t off = f.size(); f.append(payload);
            for (size_t i = 0; i < n; ++i) f[off + i] ^= mask[i & 3];
        } else f.append(payload);
        return send_all(s, f.data(), f.size());
    }
    bool send_text(const std::string& m) { return send_frame(0x1, m); }
    void send_close() { send_frame(0x8, ""); }

    // -1 нужно больше данных, 0 закрыто, 1 текст, 2 служебный фрейм обработан
    int try_frame(std::string& out) {
        if (buf.size() < 2) return -1;
        uint8_t b0 = (uint8_t)buf[0], b1 = (uint8_t)buf[1];
        bool fin = b0 & 0x80; uint8_t op = b0 & 0x0F;
        bool masked = b1 & 0x80; uint64_t len = b1 & 0x7F; size_t hdr = 2;
        if (len == 126) {
            if (buf.size() < 4) return -1;
            len = ((uint64_t)(uint8_t)buf[2] << 8) | (uint8_t)buf[3]; hdr = 4;
        } else if (len == 127) {
            if (buf.size() < 10) return -1;
            len = 0; for (int i = 0; i < 8; ++i) len = (len << 8) | (uint8_t)buf[2 + i]; hdr = 10;
        }
        if (len > 64 * 1024 * 1024) return 0;
        uint8_t mask[4] = {0, 0, 0, 0};
        if (masked) {
            if (buf.size() < hdr + 4) return -1;
            memcpy(mask, buf.data() + hdr, 4); hdr += 4;
        }
        if (buf.size() < hdr + len) return -1;
        std::string payload(buf.data() + hdr, (size_t)len);
        if (masked) for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i & 3];
        buf.erase(0, hdr + (size_t)len);
        if (op == 0x8) { send_close(); return 0; }
        if (op == 0x9) { send_frame(0xA, payload); return 2; }
        if (op == 0xA) return 2;
        if (op == 0x1 || op == 0x2) frag = payload;
        else if (op == 0x0) frag += payload;
        else return 2;
        if (fin) { out = frag; frag.clear(); return 1; }
        return 2;
    }
    int recv_msg(std::string& out) {
        for (;;) {
            int r = try_frame(out);
            if (r == 1) return 1;
            if (r == 0) return 0;
            if (r == -1) {
                char tmp[65536];
                int n = recv(s, tmp, sizeof tmp, 0);
                if (n <= 0) return 0;
                buf.append(tmp, (size_t)n);
            }
        }
    }
    void shutdown() {
        if (s != INVALID_SOCK) {
#ifdef _WIN32
            ::shutdown(s, SD_BOTH);
#else
            ::shutdown(s, SHUT_RDWR);
#endif
        }
    }
};

inline bool ws_accept(WS& w, const std::string& req) {
    std::string key = header_value(req, "sec-websocket-key");
    if (key.empty()) return false;
    std::string accept = b64_encode(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                       "Connection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n";
    return send_all(w.s, resp.data(), resp.size());
}

inline bool ws_connect(WS& w, const std::string& host, int port, const std::string& path) {
    w.s = tcp_connect(host, port);
    if (w.s == INVALID_SOCK) return false;
    w.client = true;
    srand((unsigned)time(nullptr) ^ (unsigned)(uintptr_t)&w);
    std::string rnd(16, 0);
    for (auto& c : rnd) c = (char)(rand() & 0xFF);
    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
        "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + b64_encode(rnd) +
        "\r\nSec-WebSocket-Version: 13\r\n\r\n";
    if (!send_all(w.s, req.data(), req.size())) return false;
    std::string resp; char c;
    while (resp.size() < 65536) {
        int r = recv(w.s, &c, 1, 0);
        if (r <= 0) return false;
        resp.push_back(c);
        if (resp.size() >= 4 && resp.compare(resp.size() - 4, 4, "\r\n\r\n") == 0) break;
    }
    return resp.compare(0, 12, "HTTP/1.1 101") == 0 || resp.compare(0, 12, "HTTP/1.0 101") == 0;
}
