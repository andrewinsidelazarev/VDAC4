// Сеть быстрого эмулятора (23.12.2026): функции, которые нужны pc_nat.c, — через сокеты Windows.
// Так программы ПК в эмуляторе ходят в настоящую сеть тем же кодом, что пойдёт на плату; отличается только этот файл
// (на плате его место занимает pc_wifi.h с сокетами ESP). Отдельный файл — чтобы заголовки Windows не смешивались с эмулятором.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <icmpapi.h>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
extern "C" {
#include "pc_nat.h"
}

static SOCKET tcp[PC_NAT_TCP];
static SOCKET udp[PC_NAT_UDP];
static sockaddr_in address(uint32_t ip, uint16_t port) {
    sockaddr_in a = {}; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(ip); return a;
}
static bool busy() { return WSAGetLastError() == WSAEWOULDBLOCK; }
static void no_wait(SOCKET s) { u_long on = 1; ioctlsocket(s, FIONBIO, &on); }

static int tcp_open(void *, uint32_t ip, uint16_t port) {
    for (int i = 0; i < PC_NAT_TCP; i++) if (tcp[i] == INVALID_SOCKET) {
        const SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
        if (s == INVALID_SOCKET) return -1;
        no_wait(s);
        const sockaddr_in a = address(ip, port);
        connect(s, (const sockaddr *)&a, sizeof a);
        tcp[i] = s;
        printf("  сеть: TCP %u.%u.%u.%u:%u\n", ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255, port);
        return i;
    }
    return -1;
}
static int tcp_ready(void *, int h) {
    fd_set ok, bad; FD_ZERO(&ok); FD_ZERO(&bad); FD_SET(tcp[h], &ok); FD_SET(tcp[h], &bad);
    timeval now = {0, 0};
    if (select(0, nullptr, &ok, &bad, &now) <= 0) return 0;
    return FD_ISSET(tcp[h], &ok) ? 1 : -1;
}
static int tcp_send(void *, int h, const uint8_t *d, int len) {
    const int n = send(tcp[h], (const char *)d, len, 0);
    return n > 0 ? n : busy() ? 0 : -1;
}
static int tcp_recv(void *, int h, uint8_t *d, int cap) {
    const int n = recv(tcp[h], (char *)d, cap, 0);
    return n > 0 ? n : n < 0 && busy() ? 0 : -1;
}
static void tcp_close(void *, int h) { closesocket(tcp[h]); tcp[h] = INVALID_SOCKET; }

static int udp_open(void *) {
    for (int i = 0; i < PC_NAT_UDP; i++) if (udp[i] == INVALID_SOCKET) {
        udp[i] = socket(AF_INET, SOCK_DGRAM, 0); no_wait(udp[i]);
        const sockaddr_in any = address(0, 0); bind(udp[i], (const sockaddr *)&any, sizeof any);
        return i;
    }
    return -1;
}
static void udp_send(void *, int h, uint32_t ip, uint16_t port, const uint8_t *d, int len) {
    const sockaddr_in a = address(ip, port); sendto(udp[h], (const char *)d, len, 0, (const sockaddr *)&a, sizeof a);
}
static int udp_recv(void *, int h, uint32_t *ip, uint16_t *port, uint8_t *d, int cap) {
    sockaddr_in a = {}; int al = sizeof a;
    const int n = recvfrom(udp[h], (char *)d, cap, 0, (sockaddr *)&a, &al);
    if (n < 0) return -1;
    *ip = ntohl(a.sin_addr.s_addr); *port = ntohs(a.sin_port);
    return n;
}
static void udp_close(void *, int h) { closesocket(udp[h]); udp[h] = INVALID_SOCKET; }

// ping и поиск имён в Windows ждут ответа — каждый в своём потоке, итог забирает опрос.
struct Pong { uint32_t ip; uint16_t id, seq; std::string data; };
struct Name { int job = 0, state = 0; uint32_t ip = 0; };
static std::mutex lock;
static std::vector<Pong> pongs;
static Name names[PC_NAT_NAMES];
static void ping_send(void *, uint32_t ip, uint16_t id, uint16_t seq, const uint8_t *d, int len) {
    std::thread([=, data = std::string((const char *)d, (size_t)len)] {
        const HANDLE h = IcmpCreateFile();
        std::vector<char> back(sizeof(ICMP_ECHO_REPLY) + data.size() + 64);
        const DWORD n = IcmpSendEcho(h, htonl(ip), (LPVOID)data.data(), (WORD)data.size(), nullptr, back.data(), (DWORD)back.size(), 4000);
        const ICMP_ECHO_REPLY *r = (const ICMP_ECHO_REPLY *)back.data();
        if (n && r->Status == IP_SUCCESS) { std::lock_guard<std::mutex> g(lock); pongs.push_back({ip, id, seq, std::string((const char *)r->Data, r->DataSize)}); }
        IcmpCloseHandle(h);
    }).detach();
}
static int ping_recv(void *, uint32_t *ip, uint16_t *id, uint16_t *seq, uint8_t *d, int cap) {
    std::lock_guard<std::mutex> g(lock);
    if (pongs.empty()) return -1;
    const Pong p = pongs.front(); pongs.erase(pongs.begin());
    *ip = p.ip; *id = p.id; *seq = p.seq;
    const int n = (int)p.data.size() < cap ? (int)p.data.size() : cap;
    memcpy(d, p.data.data(), (size_t)n);
    return n;
}
static void name_start(void *, int slot, const char *name) {
    int job; { std::lock_guard<std::mutex> g(lock); job = ++names[slot].job; names[slot].state = 0; }
    printf("  сеть: имя %s\n", name);
    std::thread([slot, job, n = std::string(name)] {
        addrinfo want = {}, *found = nullptr; want.ai_family = AF_INET;
        const bool ok = getaddrinfo(n.c_str(), nullptr, &want, &found) == 0 && found;
        std::lock_guard<std::mutex> g(lock);
        if (names[slot].job == job) { names[slot].ip = ok ? ntohl(((const sockaddr_in *)found->ai_addr)->sin_addr.s_addr) : 0; names[slot].state = ok ? 1 : -1; }
        if (found) freeaddrinfo(found);
    }).detach();
}
static int name_ready(void *, int slot, uint32_t *ip) { std::lock_guard<std::mutex> g(lock); *ip = names[slot].ip; return names[slot].state; }

pc_nat_host_t win_net(uint32_t (*millis)(void *), int (*room)(void *), void (*frame)(void *, const uint8_t *, int)) {
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    for (SOCKET &s : tcp) s = INVALID_SOCKET;
    for (SOCKET &s : udp) s = INVALID_SOCKET;
    return {nullptr, millis, room, frame, tcp_open, tcp_ready, tcp_send, tcp_recv, tcp_close, udp_open, udp_send, udp_recv, udp_close,
            ping_send, ping_recv, name_start, name_ready};
}
void win_sleep(int ms) { Sleep((DWORD)ms); }
unsigned win_ticks() { return GetTickCount(); }
