#pragma once
// KlassCtl — кроссплатформенные сокеты (Winsock / POSIX)
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define INVALID_SOCK INVALID_SOCKET
inline void net_init() { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); }
inline void sock_close(sock_t s) { closesocket(s); }
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
typedef int sock_t;
#define INVALID_SOCK (-1)
inline void net_init() {}
inline void sock_close(sock_t s) { close(s); }
#endif
#include <string>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <algorithm>

inline bool send_all(sock_t s, const char* p, size_t n) {
    while (n) {
        int r = send(s, p, (int)std::min(n, (size_t)(1 << 20)), 0);
        if (r <= 0) return false;
        p += r; n -= r;
    }
    return true;
}
inline sock_t tcp_connect(const std::string& host, int port) {
    addrinfo hints{}; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr; char ps[16]; snprintf(ps, 16, "%d", port);
    if (getaddrinfo(host.c_str(), ps, &hints, &res) != 0) return INVALID_SOCK;
    sock_t s = socket(res->ai_family, res->ai_socktype, 0);
    if (s != INVALID_SOCK && connect(s, res->ai_addr, (int)res->ai_addrlen) != 0) {
        sock_close(s); s = INVALID_SOCK;
    }
    freeaddrinfo(res);
    if (s != INVALID_SOCK) { int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one); }
    return s;
}
inline sock_t tcp_listen(int port) {
    sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCK) return s;
    int one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = INADDR_ANY; a.sin_port = htons((uint16_t)port);
    if (bind(s, (sockaddr*)&a, sizeof a) != 0 || listen(s, 128) != 0) { sock_close(s); return INVALID_SOCK; }
    return s;
}
inline bool read_headers(sock_t s, std::string& out) {
    out.clear(); char c;
    while (out.size() < 65536) {
        int r = recv(s, &c, 1, 0);
        if (r <= 0) return false;
        out.push_back(c);
        if (out.size() >= 4 && out.compare(out.size() - 4, 4, "\r\n\r\n") == 0) return true;
    }
    return false;
}
inline std::string header_value(const std::string& req, const std::string& name) {
    std::string low; low.reserve(req.size());
    for (char c : req) low.push_back((char)tolower((unsigned char)c));
    std::string key = "\r\n" + name + ":";
    size_t p = low.find(key);
    if (p == std::string::npos) {
        if (low.compare(0, name.size() + 1, name + ":") == 0) p = 0; else return "";
        p += name.size() + 1;
    } else p += key.size();
    size_t e = low.find("\r\n", p);
    std::string v = req.substr(p, e - p);
    size_t b = v.find_first_not_of(" \t"); size_t en = v.find_last_not_of(" \t");
    return b == std::string::npos ? "" : v.substr(b, en - b + 1);
}
