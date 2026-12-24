// Проверка сетевых задач слоя ESP без платы (23.12.2026): файл esp/main/pc_wifi.h на потоках Windows.
//
// ЧТО ПРОВЕРЯЕТСЯ. Логику соединений проверяет net_host.c, но там всё идёт в одном потоке. А в слое ESP соединение
// ведут двое: задача сети спрашивает и закрывает, помощник в это время ждёт сервера или места в сокете. Здесь
// серверы настоящие (на этом же компьютере), соединений сотни, и закрываются они когда попало: пока ещё
// открываются, пока кусок не ушёл, пока идут ответы. Требуется: байты не искажены, всё отданное до закрытия
// доходит до сервера, места и сокеты освобождаются.
#include "../sim/esp_net.c"

static int checks, errors;
#define CHECK(ok, ...) do { checks++; if (!(ok)) { if (errors++ < 20) { printf("ОШИБКА, строка %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t rnd_state = 7;
static uint32_t rnd(void) { rnd_state = rnd_state * 1664525u + 1013904223u; return rnd_state >> 8; }
static uint8_t pattern(int id, uint32_t at) { return (uint8_t)(at * 31 + at / 251 + (uint32_t)id * 77); }

// ---- сервер: первые 4 байта — номер соединения, дальше он возвращает то, что получил, и считает байты
#define LIVES 400
static volatile LONG got_bytes[LIVES], ended[LIVES], bad_bytes;
static uint16_t listen_on(SOCKET *l) {
    struct sockaddr_in a = {0}; int al = sizeof a;
    a.sin_family = AF_INET; a.sin_addr.s_addr = inet_addr("127.0.0.1");
    *l = socket(AF_INET, SOCK_STREAM, 0);
    bind(*l, (struct sockaddr *)&a, sizeof a); listen(*l, 64); getsockname(*l, (struct sockaddr *)&a, &al);
    return ntohs(a.sin_port);
}
static DWORD WINAPI echo_one(LPVOID p) {
    const SOCKET s = (SOCKET)p;
    uint8_t b[3000], head[4]; int have = 0, id = -1, n; uint32_t at = 0;
    DWORD t = 500; setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&t, sizeof t);
    while ((n = recv(s, (char *)b, sizeof b, 0)) > 0) {
        int from = 0;
        while (have < 4 && from < n) head[have++] = b[from++];
        if (have == 4 && id < 0) id = head[0] | head[1] << 8;
        for (int i = from; i < n; i++) if (b[i] != pattern(id, at++)) InterlockedIncrement(&bad_bytes);
        if (n > from) send(s, (char *)b + from, n - from, 0);
    }
    if (id >= 0 && id < LIVES) { got_bytes[id] = (LONG)at; ended[id] = 1; }
    closesocket(s);
    return 0;
}
static DWORD WINAPI echo_server(LPVOID p) {
    for (;;) { const SOCKET s = accept((SOCKET)p, NULL, NULL); if (s == INVALID_SOCKET) return 0; CloseHandle(CreateThread(NULL, 0, echo_one, (void *)s, 0, NULL)); }
}

// ---- «задача сети»: пять соединений сразу, все вызовы — из одного потока, как в net_task()
struct life { int h, id, ready, abrupt; uint32_t total, sent, back, since; uint8_t head; };
static uint32_t told[LIVES];
static void test_many(uint16_t port) {
    struct life v[PC_NAT_TCP] = {0};
    int next = 0, live = 0, full = 0, early = 0;
    for (int i = 0; i < PC_NAT_TCP; i++) v[i].h = -1;
    const uint32_t t0 = GetTickCount();
    while ((next < LIVES || live) && GetTickCount() - t0 < 60000) {
        int did = 0;
        for (int i = 0; i < PC_NAT_TCP; i++) {
            struct life *c = &v[i];
            if (c->h < 0) {
                if (next >= LIVES) continue;
                const int h = nh_tcp_open(NULL, 0x7F000001, port);
                if (h < 0) continue;                                    // место ещё держит помощник прошлого соединения
                *c = (struct life){.h = h, .id = next++, .total = rnd() % 60000, .abrupt = rnd() % 3 == 0, .since = GetTickCount()};
                live++; did = 1;
                if (c->abrupt && rnd() % 4 == 0) { nh_tcp_close(NULL, c->h); c->h = -1; live--; early++; }     // передумали сразу
                continue;
            }
            if (!c->ready) {
                const int r = nh_tcp_ready(NULL, c->h);
                CHECK(r >= 0, "соединение %d не открылось", c->id);
                if (r > 0) c->ready = did = 1;
                if (r < 0) { nh_tcp_close(NULL, c->h); c->h = -1; live--; }
                continue;
            }
            uint8_t b[6000]; int n = 0;
            if (c->head < 4) { b[0] = (uint8_t)c->id; b[1] = (uint8_t)(c->id >> 8); b[2] = b[3] = 0; n = 4; }
            else while (n < (int)(1 + rnd() % 5999) && c->sent + (uint32_t)n < c->total) { b[n] = pattern(c->id, c->sent + (uint32_t)n); n++; }
            if (n) {
                const int k = nh_tcp_send(NULL, c->h, b, n);
                CHECK(k >= 0, "соединение %d: отправка отказала", c->id);
                if (c->head < 4 && k > 0) c->head = (uint8_t)(c->head + k); else if (k > 0) c->sent += (uint32_t)k;
                if (k > 0) { did = 1; told[c->id] = c->sent; }
            }
            const int k = nh_tcp_recv(NULL, c->h, b, 1 + (int)(rnd() % 5999));
            CHECK(k >= 0, "соединение %d: сервер пропал", c->id);
            for (int j = 0; j < k; j++) if (b[j] != pattern(c->id, c->back + (uint32_t)j)) { CHECK(0, "соединение %d: ответ искажён", c->id); break; }
            if (k > 0) { c->back += (uint32_t)k; did = 1; }
            const int done = c->head == 4 && c->sent == c->total && c->back == c->total;
            if (done || k < 0 || (c->abrupt && c->sent > c->total / 2)) {
                full += done; nh_tcp_close(NULL, c->h); c->h = -1; live--;
            } else CHECK(GetTickCount() - c->since < 20000, "соединение %d стоит", c->id);
        }
        if (!did) Sleep(1);
    }
    CHECK(next == LIVES && !live, "прошло только %d соединений", next);
    for (int i = 0; i < 300 && esp_net_open; i++) Sleep(10);
    CHECK(!esp_net_open, "не закрыто сокетов: %ld", (long)esp_net_open);
    for (int i = 0; i < PC_NAT_TCP; i++) CHECK(net_conn[i].state == NC_FREE && !net_conn[i].busy, "место %d не освободилось", i);
    Sleep(300);
    int reset = 0;
    for (int i = 0; i < LIVES; i++) if (ended[i]) {
        // Закрытие с непрочитанными ответами разрывает TCP (RST), и конец может пропасть — это правило самого TCP.
        if ((uint32_t)got_bytes[i] != told[i]) reset++;
        CHECK((uint32_t)got_bytes[i] <= told[i], "сервер %d получил лишнее", i);
    }
    CHECK(!bad_bytes, "сервер получил искажённых байт: %ld", (long)bad_bytes);
    printf("соединений %d: до конца %d, раздумали сразу %d, разорвано с потерей конца %d; %u мс\n", next, full, early, reset, (unsigned)(GetTickCount() - t0));
}

// Сервер, который только слушает: всё отданное перед закрытием обязано дойти — последний кусок закрывает помощник.
static DWORD WINAPI sink_one(LPVOID p) {
    SOCKET s = accept((SOCKET)((void **)p)[0], NULL, NULL); static char b[4096]; int n; LONG at = 0;
    while ((n = recv(s, b, sizeof b, 0)) > 0) at += n;
    closesocket(s); InterlockedExchange((LONG *)((void **)p)[1], at + 1);
    return 0;
}
static void test_last(void) {
    static uint8_t b[NET_TX];
    for (int k = 0; k < 40; k++) {
        SOCKET l; const uint16_t port = listen_on(&l); volatile LONG got = 0; void *arg[2] = {(void *)l, (void *)&got};
        HANDLE t = CreateThread(NULL, 0, sink_one, arg, 0, NULL);
        const int h = nh_tcp_open(NULL, 0x7F000001, port);
        while (!nh_tcp_ready(NULL, h)) Sleep(1);
        const int n = nh_tcp_send(NULL, h, b, 1 + (int)(rnd() % NET_TX));
        nh_tcp_close(NULL, h);                                          // сразу: помощник, может быть, ещё и не начал
        CHECK(WaitForSingleObject(t, 5000) == WAIT_OBJECT_0 && got == n + 1, "последний кусок: отдано %d, дошло %ld", n, (long)got - 1);
        CloseHandle(t); closesocket(l);
    }
    // сервер не читает вовсе: отправка обязана отказать через срок sock_send, а остальные соединения — работать
    SOCKET l; const uint16_t port = listen_on(&l);
    const int h = nh_tcp_open(NULL, 0x7F000001, port);
    while (!nh_tcp_ready(NULL, h)) Sleep(1);
    const uint32_t t0 = GetTickCount(); int k = 0, busy = 0;
    while (k >= 0 && GetTickCount() - t0 < 15000) { k = nh_tcp_send(NULL, h, b, NET_TX); if (!k) { busy++; Sleep(2); } }
    CHECK(k < 0 && busy, "зависший сервер не обнаружен");
    nh_tcp_close(NULL, h); closesocket(l);
}
static void test_names(void) {
    uint32_t ip = 0; int r;
    nh_name_start(NULL, 0, "localhost");
    for (int i = 0; i < 500 && !(r = nh_name_ready(NULL, 0, &ip)); i++) Sleep(10);
    CHECK(r == 1 && ip == 0x7F000001, "localhost: %d, %08X", r, ip);
    // место занимают новым вопросом, пока старый ещё ищут: ответ обязан быть на новый
    for (int k = 0; k < 30; k++) {
        nh_name_start(NULL, 1, "no-such-name.invalid");
        Sleep(rnd() % 3);
        nh_name_start(NULL, 1, "127.0.0.9");
        for (int i = 0; i < 1000 && !(r = nh_name_ready(NULL, 1, &ip)); i++) Sleep(5);
        CHECK(r == 1 && ip == 0x7F000009, "ответ на чужой вопрос: %d, %08X", r, ip);
    }
    unsigned m[6];
    CHECK(net_numbers("A0:b1:C2:d3:E4:0f", 16, m, 6) == 6 && m[0] == 0xA0 && m[1] == 0xB1 && m[5] == 0x0F, "адрес Wi-Fi прочитан неверно");
    CHECK(net_numbers("192.168.1.255", 10, m, 4) == 4 && m[0] == 192 && m[3] == 255, "адрес IP прочитан неверно");
}
static void test_udp(void) {
    struct sockaddr_in a = {0}; int al = sizeof a;
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    a.sin_family = AF_INET; a.sin_addr.s_addr = inet_addr("127.0.0.1"); bind(s, (struct sockaddr *)&a, sizeof a); getsockname(s, (struct sockaddr *)&a, &al);
    const int h = nh_udp_open(NULL);
    uint8_t b[1472], c[1472]; uint32_t ip = 0; uint16_t port = 0;
    CHECK(h >= 0 && nh_udp_recv(NULL, h, &ip, &port, c, sizeof c) == -1, "пустой UDP что-то прочитал");
    for (int i = 0; i < 1472; i++) b[i] = (uint8_t)rnd();
    nh_udp_send(NULL, h, 0x7F000001, ntohs(a.sin_port), b, 1472);
    struct sockaddr_in f; int fl = sizeof f; char d[1500];
    const int n = recvfrom(s, d, sizeof d, 0, (struct sockaddr *)&f, &fl);
    CHECK(n == 1472 && !memcmp(d, b, 1472), "UDP туда: %d", n);
    sendto(s, d, n, 0, (struct sockaddr *)&f, fl);
    int k = -1; for (int i = 0; i < 100 && k < 0; i++) { Sleep(5); k = nh_udp_recv(NULL, h, &ip, &port, c, sizeof c); }
    CHECK(k == 1472 && !memcmp(c, b, 1472) && ip == 0x7F000001 && port == ntohs(a.sin_port), "UDP обратно: %d", k);
    nh_udp_close(NULL, h); closesocket(s);
}

static void h_none(void *c, int l) { }
static void h_tab(void *c, uint16_t p, uint8_t v) { }
static void h_nettab(void *c, uint16_t p, const uint32_t *e, int n) { }
static void h_put(void *c, const uint16_t *w, int n) { }
static void h_get(void *c, uint16_t *w, int n) { }
int main(void) {
    static const pc_hw_t hw = {.tab_set = h_tab, .irq = h_none, .irq_drop = h_none, .net_tab = h_nettab, .net_put = h_put, .net_get = h_get, .net_start = h_none};
    setvbuf(stdout, NULL, _IONBF, 0);
    CHECK(esp_net_start(&hw) != NULL && net_live, "сеть не поднялась");
    CHECK(net_card->mac[0] == 0xA2 && net_card->mac[5] == 0xF5, "адрес карты не из адреса Wi-Fi");
    SOCKET l; const uint16_t port = listen_on(&l);
    CreateThread(NULL, 0, echo_server, (void *)l, 0, NULL);
    test_names(); test_udp(); test_many(port); test_last();
    esp_net_reset(); esp_net_leave();
    CHECK(esp_net_stop(), "задачи сети не закончились");
    for (int i = 0; i < 300 && esp_net_open; i++) Sleep(10);
    CHECK(!esp_net_open, "после остановки открыто сокетов: %ld", (long)esp_net_open);
    printf("%s wifi_host: %d проверок, ошибок %d\n", errors ? "FAIL" : "PASS", checks, errors);
    return errors != 0;
}
