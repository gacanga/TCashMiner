// http_rpc.cpp - see http_rpc.h.  Apache-2.0.
#include "http_rpc.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <atomic>
#include <ctype.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define CLOSESOCK closesocket
#else
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <sys/time.h>
typedef int sock_t;
#define INVALID_SOCKET (-1)
#define CLOSESOCK close
#endif

static std::string b64(const std::string& s)
{
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    size_t i = 0;
    for (; i + 2 < s.size(); i += 3) {
        unsigned v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8) | (unsigned char)s[i + 2];
        o += t[v >> 18]; o += t[(v >> 12) & 63]; o += t[(v >> 6) & 63]; o += t[v & 63];
    }
    if (i + 1 == s.size()) {
        unsigned v = (unsigned char)s[i] << 16;
        o += t[v >> 18]; o += t[(v >> 12) & 63]; o += "==";
    } else if (i + 2 == s.size()) {
        unsigned v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8);
        o += t[v >> 18]; o += t[(v >> 12) & 63]; o += t[(v >> 6) & 63]; o += '=';
    }
    return o;
}

bool HttpRpc::set_url(const std::string& url0, const std::string& userpass)
{
    std::string url = url0;
    if (url.compare(0, 7, "http://") == 0) url = url.substr(7);
    else if (url.find("://") != std::string::npos) { err = "only http:// is supported: " + url0; return false; }
    size_t slash = url.find('/');
    std::string hp = slash == std::string::npos ? url : url.substr(0, slash);
    path = slash == std::string::npos ? "/" : url.substr(slash);
    size_t colon = hp.rfind(':');
    if (colon == std::string::npos) { err = "missing port: " + url0; return false; }
    host = hp.substr(0, colon);
    port = atoi(hp.substr(colon + 1).c_str());
    if (port <= 0 || port > 65535 || host.empty()) { err = "bad url: " + url0; return false; }
    auth_b64 = userpass.empty() ? "" : b64(userpass);
    return true;
}

bool HttpRpc::call(const std::string& method, const std::string& params_json, std::string& body, int tmo)
{
    static std::atomic<int> next_id(1);
    if (tmo < 0) tmo = timeout_ms;
    body.clear();
    std::string payload = "{\"jsonrpc\":\"1.0\",\"id\":" + std::to_string(next_id++) + ",\"method\":\"" + method + "\",\"params\":" +
                          (params_json.empty() ? "[]" : params_json) + "}";
    struct addrinfo hints, *res = nullptr;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) { err = "cannot resolve " + host; return false; }
    sock_t s = INVALID_SOCKET;
    for (struct addrinfo* a = res; a; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == INVALID_SOCKET) continue;
#ifdef _WIN32
        DWORD tv = (DWORD)tmo;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof tv);
#else
        struct timeval tv;
        tv.tv_sec = tmo / 1000;
        tv.tv_usec = (tmo % 1000) * 1000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
        if (connect(s, a->ai_addr, (int)a->ai_addrlen) == 0) break;
        CLOSESOCK(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    if (s == INVALID_SOCKET) { err = "cannot connect to " + host + ":" + std::to_string(port); return false; }
    std::string req = "POST " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " + std::to_string(payload.size()) + "\r\n";
    if (!auth_b64.empty()) req += "Authorization: Basic " + auth_b64 + "\r\n";
    req += "\r\n" + payload;
    size_t off = 0;
    while (off < req.size()) {
        int n = send(s, req.data() + off, (int)(req.size() - off), 0);
        if (n <= 0) { CLOSESOCK(s); err = "send failed"; return false; }
        off += (size_t)n;
    }
    std::string resp;
    char buf[16384];
    for (;;) {
        int n = recv(s, buf, sizeof buf, 0);
        if (n <= 0) break;
        resp.append(buf, (size_t)n);
        size_t he = resp.find("\r\n\r\n");
        if (he != std::string::npos) {
            // stop as soon as Content-Length bytes arrived (Connection: close also ends it)
            std::string hdr = resp.substr(0, he);
            for (auto& c : hdr) c = (char)tolower((unsigned char)c);
            size_t cl = hdr.find("content-length:");
            if (cl != std::string::npos) {
                size_t want = (size_t)atol(hdr.c_str() + cl + 15);
                if (resp.size() >= he + 4 + want) break;
            }
        }
    }
    CLOSESOCK(s);
    size_t he = resp.find("\r\n\r\n");
    if (he == std::string::npos) { err = resp.empty() ? "no answer (timeout?)" : "bad HTTP answer"; return false; }
    int code = 0;
    if (resp.compare(0, 5, "HTTP/") == 0) {
        size_t sp = resp.find(' ');
        if (sp != std::string::npos) code = atoi(resp.c_str() + sp + 1);
    }
    body = resp.substr(he + 4);
    if (code == 401 || code == 403) { err = "HTTP " + std::to_string(code) + " (RPC authentication)"; return false; }
    if (body.empty()) { err = "HTTP " + std::to_string(code) + " with an empty body"; return false; }
    return true;
}
