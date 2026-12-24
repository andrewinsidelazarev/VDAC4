// Файл pc_wifi.h слоя ESP — на обычном компьютере (23.12.2026).
//
// ЗАЧЕМ. В pc_wifi.h работают сразу несколько задач: одна обслуживает ПК, вторая — сеть, ещё четыре ждут серверов.
// Ошибки в таких местах (кто-то закрыл сокет, пока другой в него пишет) не видны ни сборке, ни проверке pc_nat.c.
// Здесь файл включён как есть, а таблица функций прошивки сделана на потоках и сокетах Windows с тем же поведением:
// sock_open ждёт соединения, sock_send — места, sock_recv(…, 0) не ждёт. Эмулятор берёт это при net=2
// (pc_fast.cpp), проверка — tests/wifi_host.c. Сырых сокетов у обычной программы Windows нет, поэтому ping здесь не идёт.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zm_app.h"
#include "pc_machine.h"
#include "esp_net.h"

static const zm_core_t *core;
static volatile int running = 1;
static pc_machine_t machine;
static void *wake;
static uint32_t core_version = 0x08020000u;
#define close lwip_close_fd                     // в прошивке это close() из lwIP, а не из библиотеки C
#include "pc_wifi.h"

// ---- задачи, замки, сигналы
static void z_log(const char *f, ...) { va_list a; va_start(a, f); char s[300]; vsnprintf(s, sizeof s, f, a); va_end(a); printf("  [слой] %s\n", s); }
static uint32_t z_millis(void) { return GetTickCount(); }
static void z_delay(uint32_t ms) { Sleep(ms); }
static void *z_mutex(void) { CRITICAL_SECTION *c = malloc(sizeof *c); InitializeCriticalSection(c); return c; }
static void z_lock(void *m) { EnterCriticalSection(m); }
static void z_unlock(void *m) { LeaveCriticalSection(m); }
static void *z_signal(void) { return CreateEventA(NULL, FALSE, FALSE, NULL); }          // как двоичный семафор: один отпускает одного
static void z_give(void *s) { SetEvent(s); }
static int z_wait(void *s, uint32_t ms) { return WaitForSingleObject(s, ms) == WAIT_OBJECT_0 ? ZM_OK : ZM_TIMEOUT; }
struct start { zm_task_fn fn; void *arg; };
static DWORD WINAPI z_run(LPVOID p) { struct start s = *(struct start *)p; free(p); s.fn(s.arg); return 0; }
static int z_task(zm_task_fn fn, void *arg, uint32_t stack, uint8_t prio, int8_t cpu) {
    struct start *s = malloc(sizeof *s); s->fn = fn; s->arg = arg; (void)stack; (void)prio; (void)cpu;
    return CreateThread(NULL, 0, z_run, s, 0, NULL) ? ZM_OK : ZM_NO_MEMORY;
}
static void *z_alloc(size_t n, uint32_t caps) { (void)caps; return malloc(n); }

// ---- сокеты прошивки (module_app.cpp): пять мест
static SOCKET z_sock[5] = {INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET, INVALID_SOCKET};
static CRITICAL_SECTION z_guard;
volatile LONG esp_net_open;                     // сколько сокетов открыто сейчас: проверка смотрит, все ли закрыты
static void no_wait(SOCKET s, u_long on) { ioctlsocket(s, FIONBIO, &on); }
static int z_open(int is_udp, const char *host, uint16_t port, uint32_t ms) {
    struct sockaddr_in a = {0}; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = inet_addr(host);
    const SOCKET s = socket(AF_INET, is_udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    no_wait(s, 1);
    connect(s, (struct sockaddr *)&a, sizeof a);
    fd_set w, e; FD_ZERO(&w); FD_ZERO(&e); FD_SET(s, &w); FD_SET(s, &e);
    struct timeval tv = {(long)(ms / 1000), (long)(ms % 1000) * 1000};
    if (select(0, NULL, &w, &e, &tv) <= 0 || !FD_ISSET(s, &w)) { closesocket(s); return ZM_ERROR; }
    no_wait(s, 0);
    DWORD t = 3000; setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&t, sizeof t);
    int slot = -1;
    EnterCriticalSection(&z_guard);
    for (int i = 0; i < 5 && slot < 0; i++) if (z_sock[i] == INVALID_SOCKET) { z_sock[i] = s; slot = i; }
    LeaveCriticalSection(&z_guard);
    if (slot < 0) closesocket(s); else InterlockedIncrement(&esp_net_open);
    return slot;
}
static int z_send(int h, const void *d, uint32_t n) {
    const char *p = d;
    while (n) { const int k = send(z_sock[h], p, (int)n, 0); if (k <= 0) return ZM_ERROR; p += k; n -= (uint32_t)k; }
    return ZM_OK;
}
static int z_recv(int h, void *d, uint32_t n, uint32_t ms) {
    if (h < 0 || z_sock[h] == INVALID_SOCKET) return -1;
    fd_set r; FD_ZERO(&r); FD_SET(z_sock[h], &r);
    struct timeval tv = {(long)(ms / 1000), (long)(ms % 1000) * 1000};
    const int ready = select(0, &r, NULL, NULL, &tv);
    if (ready <= 0) return ready ? -1 : 0;
    const int k = recv(z_sock[h], d, (int)n, 0);
    return k > 0 ? k : -1;
}
static void z_close(int h) {
    EnterCriticalSection(&z_guard);
    const SOCKET s = z_sock[h]; z_sock[h] = INVALID_SOCKET;
    LeaveCriticalSection(&z_guard);
    if (s != INVALID_SOCKET) { closesocket(s); InterlockedDecrement(&esp_net_open); }
}
static int z_resolve(const char *host, char ip[16]) {
    struct addrinfo want = {0}, *f = NULL; want.ai_family = AF_INET;
    if (getaddrinfo(host, NULL, &want, &f) || !f) return ZM_NOT_FOUND;
    snprintf(ip, 16, "%s", inet_ntoa(((struct sockaddr_in *)f->ai_addr)->sin_addr));
    freeaddrinfo(f);
    return ZM_OK;
}
static int z_wifi(char ssid[33], char ip[16], char mac[18]) { strcpy(ssid, "test"); strcpy(ip, "0.0.0.0"); strcpy(mac, "A0:B1:C2:D3:E4:F5"); return ZM_OK; }

// ---- те функции lwIP, что берёт pc_wifi.h
int lwip_socket(int domain, int type, int protocol) {
    (void)domain; (void)protocol;
    if (type != NET_DGRAM) return -1;
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    no_wait(s, 1); InterlockedIncrement(&esp_net_open);
    return (int)s;
}
static struct sockaddr_in from_lwip(const struct net_addr *a) { struct sockaddr_in w = {0}; w.sin_family = AF_INET; w.sin_port = a->port; w.sin_addr.s_addr = a->ip; return w; }
int lwip_sendto(int s, const void *d, size_t n, int flags, const struct net_addr *to, uint32_t tolen) {
    if (to->family != 2 || to->len != 16 || tolen != 16 || flags != NET_DONTWAIT) { printf("  lwip_sendto: неверный адрес\n"); return -1; }
    const struct sockaddr_in a = from_lwip(to);
    return sendto((SOCKET)s, d, (int)n, 0, (const struct sockaddr *)&a, sizeof a);
}
int lwip_recvfrom(int s, void *d, size_t n, int flags, struct net_addr *from, uint32_t *fromlen) {
    struct sockaddr_in a = {0}; int al = sizeof a; (void)flags; (void)fromlen;
    const int k = recvfrom((SOCKET)s, d, (int)n, 0, (struct sockaddr *)&a, &al);
    from->port = a.sin_port; from->ip = a.sin_addr.s_addr;
    return k;
}
int lwip_close_fd(int s) { InterlockedDecrement(&esp_net_open); return closesocket((SOCKET)s); }

// ---- вместо pc_machine.c: у эмулятора свои связи с портами
static const pc_hw_t *the_hw;
void pc_machine_net(pc_machine_t *m, pc_net_t *net, const uint8_t mac[6], void (*tx)(void *, const uint8_t *, int), void *ctx) {
    (void)m; pc_net_init(net, the_hw, mac, tx, ctx);
}

pc_net_t *esp_net_start(const pc_hw_t *hw) {
    static zm_core_t c;
    WSADATA w; WSAStartup(MAKEWORD(2, 2), &w);
    InitializeCriticalSection(&z_guard);
    c.log = z_log; c.millis = z_millis; c.delay = z_delay; c.mutex_create = z_mutex; c.mutex_lock = z_lock; c.mutex_unlock = z_unlock;
    c.signal_create = z_signal; c.signal_give = z_give; c.signal_wait = z_wait; c.task_start = z_task; c.alloc = z_alloc;
    c.sock_open = z_open; c.sock_send = z_send; c.sock_recv = z_recv; c.sock_close = z_close; c.net_resolve = z_resolve; c.wifi_info = z_wifi;
    core = &c; the_hw = hw;
    if (!wake) wake = z_signal();
    net_start();
    return net_card;
}
void esp_net_wait(int ms) { z_wait(wake, (uint32_t)ms); }
int esp_net_poll(void) { return net_to_pc(); }
int esp_net_active(void) { return pc_nat_active(net_nat); }
void esp_net_reset(void) { net_reset(); }
void esp_net_leave(void) { net_leave(); }
int esp_net_stop(void) { running = 0; for (int i = 0; i < 2000 && !net_finished(); i++) Sleep(10); return net_finished(); }
