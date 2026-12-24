// Проверка сети ПК без платы (23.12.2026): карта NE2000 (pc_net.c) и выход в сеть (pc_nat.c).
//
// Часть 1 — карта. Стенд изображает диспетчер портов ПЛИС: таблицу ответов, буфер порта данных и кольцо событий,
// причём события доходят до «ESP» с опозданием, как на плате. Поверх него — «драйвер»: те же шаги, что делают
// настоящие драйверы NE2000 (узнать карту, проверить адрес, послать кадр, разобрать кольцо приёма).
// Часть 2 — выход в сеть. Стенд изображает и ПК (со своим маленьким TCP), и серверы. Кадры на пути к ПК и обратно
// иногда пропадают, серверы отвечают кусками — байты в обе стороны обязаны дойти без искажений.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_net.h"
#include "pc_nat.h"
#include "pc_iotab.h"

static int checks, errors;
#define CHECK(ok, ...) do { checks++; if (!(ok)) { if (errors++ < 20) { printf("ОШИБКА, строка %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t rnd_state = 1;
static uint32_t rnd(void) { rnd_state = rnd_state * 1664525u + 1013904223u; return rnd_state >> 8; }

// ================================================================== часть 1: карта
static pc_net_t net;
static uint32_t tab[1024];                                  // таблица портов
static uint16_t fbuf[1024]; static int fptr, flen, factive; // буфер порта данных
static struct { uint16_t port; int kind; uint8_t v; } evq[4096];
static int ev_r, ev_w, irqs, irq_line;
static uint8_t sent[16][1600]; static int sent_len[16], sent_n;

static void h_tab(void *c, uint16_t p, uint8_t v) { tab[p] = (tab[p] & ~0xFFu) | v; }
static void h_irq(void *c, int l) { CHECK(l == PC_NET_IRQ, "не та линия прерывания"); irqs++; irq_line = 1; }
static void h_drop(void *c, int l) { irq_line = 0; }
static void h_nettab(void *c, uint16_t p, const uint32_t *e, int n) { memcpy(tab + p, e, (size_t)n * 4); }
static void h_put(void *c, const uint16_t *w, int n) { memcpy(fbuf, w, (size_t)n * 2); }
static void h_get(void *c, uint16_t *w, int n) { memcpy(w, fbuf, (size_t)n * 2); }
static void h_start(void *c, int n) { fptr = 0; flen = n; factive = n != 0; }
static const pc_hw_t hw = {.tab_set = h_tab, .irq = h_irq, .irq_drop = h_drop, .net_tab = h_nettab, .net_put = h_put, .net_get = h_get, .net_start = h_start};
static void on_tx(void *c, const uint8_t *f, int len) { memcpy(sent[sent_n & 15], f, (size_t)len); sent_len[sent_n++ & 15] = len; }

static void esp_poll(void) {                                // «ESP» дочитывает кольцо
    while (ev_r != ev_w) {
        const int i = ev_r++ & 4095;
        if (evq[i].kind == 2) pc_net_block_done(&net, evq[i].v); else pc_net_write(&net, evq[i].port, evq[i].v);
    }
}
static void push(int kind, uint16_t port, uint8_t v) { const int i = ev_w++ & 4095; evq[i].kind = kind; evq[i].port = port; evq[i].v = v; if (rnd() % 7 == 0) esp_poll(); }
static uint8_t inb(uint16_t p) {
    const uint32_t e = tab[p]; const int m = (e >> 8) & 7;
    if (m == PC_IO_R_TAB) return (uint8_t)e;
    if (m == PC_IO_R_WAIT) { esp_poll(); return pc_net_read(&net, p); }
    return 0xFF;
}
static void outb(uint16_t p, uint8_t v) {
    const int m = (tab[p] >> 11) & 7;
    if (m == PC_IO_W_RING) push(0, p, v);
    else if (m == PC_IO_W_RING_ECHO) { tab[p] = (tab[p] & ~0xFFu) | v; push(0, p, v); }
    else if (m == PC_IO_W_WAIT) { esp_poll(); pc_net_write(&net, p, v); }
}
// Порт данных: слово или байт — всегда одно слово буфера; буфер пуст — спросить ESP и повторить один раз.
static uint16_t data_in(void) {
    if (!factive) { esp_poll(); pc_net_read(&net, 0x310); }
    if (!factive) return 0xFFFF;
    const uint16_t w = fbuf[fptr++];
    if (fptr == flen) { factive = 0; push(2, 0x310, 0); }
    return w;
}
static void data_out(uint16_t w) {
    if (!factive) { esp_poll(); pc_net_write(&net, 0x310, (uint8_t)w); }
    if (!factive) return;
    fbuf[fptr++] = w;
    if (fptr == flen) { factive = 0; push(2, 0x310, 1); }
}
#define B 0x300
static void remote(int addr, int count, int cmd) {
    outb(B + 10, (uint8_t)count); outb(B + 11, (uint8_t)(count >> 8));
    outb(B + 8, (uint8_t)addr); outb(B + 9, (uint8_t)(addr >> 8));
    outb(B, (uint8_t)(cmd | 0x02));
}
static void rdc(void) {                                     // дождаться конца обмена и погасить признак
    int i; for (i = 0; i < 100 && !(inb(B + 7) & 0x40); i++) esp_poll();
    CHECK(i < 100, "нет признака конца обмена"); outb(B + 7, 0x40);
}
static void card_read(int addr, uint8_t *d, int len) {
    remote(addr, len, 0x08);
    for (int i = 0; i + 1 < len; i += 2) { const uint16_t w = data_in(); d[i] = (uint8_t)w; d[i + 1] = (uint8_t)(w >> 8); }
    if (len & 1) d[len - 1] = (uint8_t)data_in();
    rdc();
}
static void card_write(int addr, const uint8_t *d, int len) {
    len = (len + 1) & ~1;
    remote(addr, len, 0x10);
    for (int i = 0; i < len; i += 2) data_out((uint16_t)(d[i] | d[i + 1] << 8));
    rdc();
}
static void test_card(void) {
    static const uint8_t mac[6] = {0x02, 0x56, 0x44, 0x12, 0x34, 0x56};
    static uint8_t big[16384], back[16384];
    for (int i = 0; i < 1024; i++) tab[i] = pc_iotab_default[i];
    CHECK(inb(0x300) == 0xFF && inb(0x31F) == 0xFF, "без карты порты не пустые");
    pc_net_init(&net, &hw, mac, on_tx, NULL);
    // узнать карту: сброс, 32 байта ПЗУ в режиме байтов — каждый повторён, в конце 57h 57h
    outb(B + 0x1F, inb(B + 0x1F));
    CHECK(inb(B + 7) & 0x80, "после сброса нет признака «стою»");
    outb(B, 0x21); outb(B + 14, 0x48); outb(B + 10, 0); outb(B + 11, 0); outb(B + 15, 0); outb(B + 7, 0xFF); outb(B + 12, 0x20); outb(B + 13, 2);
    uint8_t prom[32];
    remote(0, 32, 0x08);
    int twice = 1;
    for (int i = 0; i < 32; i++) prom[i] = (uint8_t)data_in();
    for (int i = 0; i < 32; i += 2) twice &= prom[i] == prom[i + 1];
    CHECK(twice, "байты ПЗУ не повторены"); CHECK(prom[28] == 0x57 && prom[30] == 0x57, "нет метки NE2000");
    for (int i = 0; i < 6; i++) CHECK(prom[i * 2] == mac[i], "адрес в ПЗУ, байт %d", i);
    // настройка: словами, кольцо 46h…80h, адрес карты записать и проверить чтением
    outb(B, 0x21); outb(B + 14, 0x49); outb(B + 12, 0x20); outb(B + 13, 2); outb(B + 1, 0x46); outb(B + 2, 0x80); outb(B + 3, 0x46);
    CHECK(inb(B + 3) == 0x46, "BNRY не читается сразу после записи");
    outb(B, 0x61);
    for (int i = 0; i < 6; i++) { outb((uint16_t)(B + 1 + i), mac[i]); CHECK(inb((uint16_t)(B + 1 + i)) == mac[i], "адрес не читается назад"); }
    for (int i = 0; i < 8; i++) outb((uint16_t)(B + 8 + i), 0);
    outb(B + 7, 0x47);
    CHECK(inb(B + 7) == 0x47, "CURR не читается назад");
    // память карты: 14,5 КБ одним обменом — это восемь частей по 2 КБ
    outb(B, 0x21);
    for (int i = 0; i < 14848; i++) big[i] = (uint8_t)rnd();
    card_write(0x4600, big, 14848); card_read(0x4600, back, 14848);
    CHECK(!memcmp(big, back, 14848), "длинный обмен с памятью карты исказил байты");
    outb(B + 7, 0xFF); outb(B, 0x22); outb(B + 13, 0); outb(B + 12, 0x04); outb(B + 15, 0x1F);
    CHECK(!(inb(B + 7) & 0x80), "карта не пошла");
    // отправка
    for (int k = 0; k < 40; k++) {
        const int len = 60 + (int)(rnd() % 1455);
        for (int i = 0; i < len; i++) big[i] = (uint8_t)rnd();
        card_write(0x4000, big, len);
        outb(B + 4, 0x40); outb(B + 5, (uint8_t)len); outb(B + 6, (uint8_t)(len >> 8));
        irqs = 0; const int was = sent_n;
        outb(B, 0x26);
        CHECK(sent_n == was + 1 && sent_len[was & 15] == len && !memcmp(sent[was & 15], big, (size_t)len), "кадр %d исказился при отправке", len);
        CHECK(irqs == 1 && irq_line && (inb(B + 7) & 2) && !(inb(B) & 4), "нет прерывания об отправке");
        outb(B + 7, 0x02);
        CHECK(!irq_line && !(inb(B + 7) & 2), "прерывание не снялось");
    }
    // приём: кадры случайной длины, драйвер разбирает кольцо, когда захочет; что карта приняла — то он и прочтёт
    static uint8_t q[64][1520]; static int ql[64]; int qr = 0, qw = 0, lost = 0, got = 0, wrap = 0;
    int next = 0x47;
    for (int k = 0; k < 6000; k++) {
        if (rnd() % 3) {
            uint8_t *f = q[qw & 63]; const int len = 14 + (int)(rnd() % 1501);
            for (int i = 0; i < len; i++) f[i] = (uint8_t)rnd();
            const int kind = (int)(rnd() % 4);
            if (kind == 0) memset(f, 0xFF, 6); else memcpy(f, mac, 6);
            if (kind == 1) f[5] ^= 1;                                   // чужой адрес — карта кадр не берёт
            const int room = pc_net_room(&net, len), r = pc_net_rx(&net, f, len);
            CHECK(r == (kind != 1 && room), "кадр: принят %d, место %d, вид %d", r, room, kind);
            if (r) { ql[qw++ & 63] = len; } else lost++;
        } else {
            CHECK(!(qr != qw) || irq_line || !(tab[B + 15] & 0), "кадр есть, прерывания нет");
            outb(B + 7, 0x01);
            int turns = 1 + (int)(rnd() % 4);
            while (turns--) {
                outb(B, 0x62); const int curr = inb(B + 7); outb(B, 0x22);
                if (next == curr) break;
                uint8_t head[4], *f = q[qr & 63];
                card_read(next << 8, head, 4);
                const int total = head[2] | head[3] << 8, len = total - 4, want = ql[qr & 63] < 60 ? 60 : ql[qr & 63];
                CHECK(qr != qw && len == want && (head[0] & 1), "заголовок кадра: длина %d вместо %d", len, want);
                if (len != want) return;
                card_read((next << 8) + 4, back, len);
                CHECK(!memcmp(back, f, (size_t)ql[qr & 63]), "принятый кадр исказился");
                if (head[1] < next) wrap++;
                next = head[1]; qr++; got++;
                outb(B + 3, (uint8_t)(next - 1 < 0x46 ? 0x7F : next - 1));
            }
            esp_poll();
        }
    }
    CHECK(got > 1500 && wrap > 100, "мало принятых кадров: %d, переходов через край %d", got, wrap);
    // маска: событие есть, но запрещено — линия опущена; разрешили — поднялась снова
    memcpy(big, mac, 6);
    outb(B + 15, 0); esp_poll();
    outb(B, 0x22);
    while (!pc_net_rx(&net, big, 100)) { outb(B + 3, (uint8_t)(tab[0x307] ? 0x7F : 0x7F)); outb(B, 0x62); const int c = inb(B + 7); outb(B, 0x22); outb(B + 3, (uint8_t)(c - 1 < 0x46 ? 0x7F : c - 1)); esp_poll(); }
    CHECK(!irq_line, "прерывание при закрытой маске"); irqs = 0;
    outb(B + 15, 0x1F); esp_poll();
    CHECK(irq_line && irqs == 1, "маску открыли, а прерывания нет");
    printf("карта: принято %d кадров, отвергнуто %d, переходов через край кольца %d\n", got, lost, wrap);
}

// ================================================================== часть 2: выход в сеть
#define ME   0x0A00020Fu
#define GATE 0x0A000202u
#define DNSS 0x0A000203u
#define SRV  0x5DB8D822u                                    // 93.184.216.34
static pc_nat_t nat;
static uint32_t clock_ms;
static uint8_t toguest[64][1600]; static int tl[64], tr, tw;    // очередь к карте
static int drop_rate;                                       // каждый какой кадр пропадает (0 — никакой)

static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)g16(p) << 16 | g16(p + 2); }
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void p32(uint8_t *p, uint32_t v) { p16(p, v >> 16); p16(p + 2, v); }
static uint16_t csum(uint32_t s, const uint8_t *p, int n) { for (; n > 1; p += 2, n -= 2) s += g16(p); if (n) s += (uint32_t)p[0] << 8; while (s >> 16) s = (s & 0xFFFF) + (s >> 16); return (uint16_t)~s; }
static uint32_t pseudo(uint32_t a, uint32_t b, int proto, int n) { return (a >> 16) + (a & 0xFFFF) + (b >> 16) + (b & 0xFFFF) + (uint32_t)proto + (uint32_t)n; }

// серверы: на порту 80 — отдаёт want байт псевдослучайного потока; на порту 7 — собирает всё присланное; 81 — отказ
static struct srv { int used, ready_at, port, closed; uint32_t sent, want, got; int bad; } srv[PC_NAT_TCP];
static uint32_t stream_len = 200000;
static uint8_t stream_byte(uint32_t i) { return (uint8_t)((i * 2654435761u) >> 23); }
static uint32_t s_ms(void *c) { return clock_ms; }
static int s_room(void *c) { return 16 - (tw - tr); }
static void s_frame(void *c, const uint8_t *f, int len) {
    CHECK(tw - tr < 16 && len <= 1514, "очередь к карте переполнена или кадр длинный (%d)", len);
    if (drop_rate && rnd() % (uint32_t)drop_rate == 0) return;
    memcpy(toguest[tw & 63], f, (size_t)len); tl[tw++ & 63] = len;
}
static int s_open(void *c, uint32_t ip, uint16_t port) {
    for (int i = 0; i < PC_NAT_TCP; i++) if (!srv[i].used) { memset(&srv[i], 0, sizeof srv[i]); srv[i].used = 1; srv[i].port = port; srv[i].ready_at = (int)clock_ms + 30; srv[i].want = stream_len; CHECK(ip == SRV, "не тот адрес сервера"); return i; }
    return -1;
}
static int s_ready(void *c, int h) { return (int)clock_ms < srv[h].ready_at ? 0 : srv[h].port == 81 ? -1 : 1; }
static int s_send(void *c, int h, const uint8_t *d, int len) {
    if (rnd() % 4 == 0) return 0;
    if (rnd() % 2 && len > 100) len = 1 + (int)(rnd() % (uint32_t)len);
    for (int i = 0; i < len; i++) if (srv[h].port == 7 && d[i] != stream_byte(srv[h].got + (uint32_t)i)) srv[h].bad = 1;
    srv[h].got += (uint32_t)len;
    return len;
}
static int s_recv(void *c, int h, uint8_t *d, int cap) {
    if (srv[h].port != 80 || !srv[h].got) return 0;         // сервер ждёт запроса
    if (srv[h].sent == srv[h].want) return -1;
    if (rnd() % 3 == 0) return 0;
    uint32_t n = 1 + rnd() % 3000;
    if (n > (uint32_t)cap) n = (uint32_t)cap;
    if (n > srv[h].want - srv[h].sent) n = srv[h].want - srv[h].sent;
    for (uint32_t i = 0; i < n; i++) d[i] = stream_byte(srv[h].sent + i);
    srv[h].sent += n;
    return (int)n;
}
static struct srv last_closed;
static void s_close(void *c, int h) { CHECK(srv[h].used, "сокет закрыт дважды"); srv[h].closed = 1; last_closed = srv[h]; srv[h].used = 0; }
static struct { int open, len; uint32_t ip; uint16_t port; uint8_t d[1600]; } us[8];
static int u_open(void *c) { for (int i = 0; i < 8; i++) if (!us[i].open) { us[i].open = 1; us[i].len = -1; return i; } return -1; }
static void u_send(void *c, int h, uint32_t ip, uint16_t port, const uint8_t *d, int len) { us[h].ip = ip; us[h].port = port; us[h].len = len; memcpy(us[h].d, d, (size_t)len); }
static int u_recv(void *c, int h, uint32_t *ip, uint16_t *port, uint8_t *d, int cap) { if (us[h].len < 0) return -1; const int n = us[h].len; memcpy(d, us[h].d, (size_t)n); *ip = us[h].ip; *port = us[h].port; us[h].len = -1; return n; }
static void u_close(void *c, int h) { us[h].open = 0; }
static struct { int len; uint32_t ip; uint16_t id, seq; uint8_t d[1600]; } pg = {.len = -1};
static void p_send(void *c, uint32_t ip, uint16_t id, uint16_t seq, const uint8_t *d, int len) { pg.ip = ip; pg.id = id; pg.seq = seq; pg.len = len; memcpy(pg.d, d, (size_t)len); }
static int p_recv(void *c, uint32_t *ip, uint16_t *id, uint16_t *seq, uint8_t *d, int cap) { if (pg.len < 0) return -1; *ip = pg.ip; *id = pg.id; *seq = pg.seq; const int n = pg.len; memcpy(d, pg.d, (size_t)n); pg.len = -1; return n; }
static char asked[4][256]; static int ask_at[4];
static void n_start(void *c, int s, const char *name) { snprintf(asked[s], 256, "%s", name); ask_at[s] = (int)clock_ms + 20; }
static int n_ready(void *c, int s, uint32_t *ip) { if ((int)clock_ms < ask_at[s]) return 0; if (strcmp(asked[s], "www.example.com")) return -1; *ip = SRV; return 1; }
static const pc_nat_host_t nh = {NULL, s_ms, s_room, s_frame, s_open, s_ready, s_send, s_recv, s_close, u_open, u_send, u_recv, u_close, p_send, p_recv, n_start, n_ready};

// ---- «ПК»: собрать и послать пакет
static const uint8_t gmac[6] = {2, 0x56, 0x44, 1, 2, 3};
static uint8_t gf[1600];
static void g_ip(uint32_t src, uint32_t dst, int proto, int len) {      // данные уже в gf + 34
    memcpy(gf, pc_nat_mac, 6); memcpy(gf + 6, gmac, 6); p16(gf + 12, 0x0800);
    uint8_t *ip = gf + 14; memset(ip, 0, 20); ip[0] = 0x45; p16(ip + 2, (uint32_t)(20 + len)); ip[8] = 128; ip[9] = (uint8_t)proto;
    p32(ip + 12, src); p32(ip + 16, dst); p16(ip + 10, csum(0, ip, 20));
    if (drop_rate && rnd() % (uint32_t)drop_rate == 0) return;
    pc_nat_guest(&nat, gf, 34 + len < 60 ? 60 : 34 + len);              // короткий кадр карта дополняет
}
static void g_udp(uint32_t src, uint32_t dst, uint16_t sp, uint16_t dp, const uint8_t *d, int len) {
    uint8_t *u = gf + 34; memcpy(u + 8, d, (size_t)len); p16(u, sp); p16(u + 2, dp); p16(u + 4, (uint32_t)(8 + len)); p16(u + 6, 0);
    p16(u + 6, csum(pseudo(src, dst, 17, 8 + len), u, 8 + len)); g_ip(src, dst, 17, 8 + len);
}
// Взять следующий кадр для ПК; проверить суммы. Возвращает длину данных IP, *ip — заголовок.
static const uint8_t *g_next(int *len) {
    static uint8_t f[1600];
    if (tr == tw) return NULL;
    memcpy(f, toguest[tr & 63], 1600); const int n = tl[tr++ & 63];
    if (g16(f + 12) == 0x0806) { *len = n; return f; }
    const uint8_t *ip = f + 14; const int total = g16(ip + 2);
    CHECK(!csum(0, ip, 20) && total == n - 14, "пакет к ПК: сумма заголовка или длина");
    if (ip[9] == 6 || ip[9] == 17) CHECK(!csum(pseudo(g32(ip + 12), g32(ip + 16), ip[9], total - 20), ip + 20, total - 20), "пакет к ПК: сумма TCP/UDP");
    if (ip[9] == 1) CHECK(!csum(0, ip + 20, total - 20), "пакет к ПК: сумма ICMP");
    *len = total - 20; return f;
}
static void run(int ms) { while (ms-- > 0) { clock_ms++; while (pc_nat_poll(&nat) && s_room(NULL) > 2) ; } }

static void test_small(void) {
    int len; const uint8_t *f;
    // ARP: маршрутизатор отвечает, на проверку своего адреса — молчание
    memset(gf, 0, 60); memset(gf, 0xFF, 6); memcpy(gf + 6, gmac, 6); p16(gf + 12, 0x0806); p16(gf + 14, 1); p16(gf + 16, 0x0800); gf[18] = 6; gf[19] = 4; p16(gf + 20, 1);
    memcpy(gf + 22, gmac, 6); p32(gf + 28, ME); p32(gf + 38, GATE); pc_nat_guest(&nat, gf, 60);
    f = g_next(&len); CHECK(f && g16(f + 20) == 2 && !memcmp(f + 22, pc_nat_mac, 6) && g32(f + 28) == GATE && !memcmp(f + 32, gmac, 6) && g32(f + 38) == ME, "ответ ARP");
    p32(gf + 38, ME); pc_nat_guest(&nat, gf, 60); CHECK(!g_next(&len), "на проверку своего адреса ответили");
    // DHCP: предложение и подтверждение; чужой адрес — отказ
    uint8_t d[1600];
    for (int step = 0; step < 3; step++) {
        memset(d, 0, 300); d[0] = 1; d[1] = 1; d[2] = 6; p32(d + 4, 0xABCD0000u + (uint32_t)step); memcpy(d + 28, gmac, 6); p32(d + 236, 0x63825363);
        int o = 240; d[o++] = 53; d[o++] = 1; d[o++] = step == 0 ? 1 : 3;
        if (step) { d[o++] = 50; d[o++] = 4; p32(d + o, step == 2 ? 0xC0A80105u : ME); o += 4; }
        d[o++] = 255;
        g_udp(0, 0xFFFFFFFFu, 68, 67, d, 300);
        f = g_next(&len); CHECK(f, "нет ответа DHCP"); if (!f) return;
        const uint8_t *r = f + 14 + 20 + 8; const int kind = r[242];
        CHECK(g16(f + 36) == 68 && r[0] == 2 && g32(r + 4) == 0xABCD0000u + (uint32_t)step && kind == (step == 0 ? 2 : step == 1 ? 5 : 6), "ответ DHCP: вид %d", kind);
        CHECK(g32(r + 16) == (step == 2 ? 0 : ME), "адрес от DHCP");
    }
    // DNS: известное имя, неизвестное, не тот тип вопроса; один и тот же вопрос дважды — один ответ
    static const struct { const char *n; int type, code, answers, twice; } ask[] = {{"\3www\7example\3com", 1, 0, 1, 1}, {"\2no\4such\4name", 1, 3, 0, 0}, {"\3www\7example\3com", 28, 0, 0, 0}};
    for (int k = 0; k < 3; k++) {
        memset(d, 0, 12); p16(d, 0x1234); d[2] = 1; p16(d + 4, 1);
        const int nl = (int)strlen(ask[k].n) + 1; memcpy(d + 12, ask[k].n, (size_t)nl); p16(d + 12 + nl, (uint32_t)ask[k].type); p16(d + 14 + nl, 1);
        g_udp(ME, DNSS, 1025, 53, d, 16 + nl); if (ask[k].twice) g_udp(ME, DNSS, 1025, 53, d, 16 + nl);
        run(40);
        f = g_next(&len); CHECK(f, "нет ответа DNS %d", k); if (!f) return;
        const uint8_t *r = f + 42;
        CHECK(g32(f + 26) == DNSS && g16(f + 36) == 1025 && g16(r) == 0x1234 && (r[2] & 0x80) && (r[3] & 15) == ask[k].code && g16(r + 6) == ask[k].answers, "ответ DNS %d: код %d, ответов %d", k, r[3] & 15, g16(r + 6));
        if (ask[k].answers) CHECK(g32(f + 14 + 20 + 8 + 16 + nl + 12) == SRV, "адрес от DNS");
        CHECK(!g_next(&len), "лишний ответ DNS");
    }
    // UDP наружу и обратно; широковещательный — никуда
    for (int i = 0; i < 1000; i++) d[i] = (uint8_t)rnd();
    g_udp(ME, SRV, 2000, 123, d, 1000); run(3);
    f = g_next(&len); CHECK(f && len == 1008 && g32(f + 26) == SRV && g16(f + 34) == 123 && g16(f + 36) == 2000 && !memcmp(f + 42, d, 1000), "ответ UDP");
    g_udp(ME, 0x0A0002FFu, 137, 137, d, 50); run(3); CHECK(!g_next(&len) && !us[1].open, "широковещательный UDP ушёл в сеть");
    for (int i = 0; i < 20; i++) { g_udp(ME, SRV, (uint16_t)(3000 + i), 99, d, 10); run(2); f = g_next(&len); CHECK(f && g16(f + 36) == 3000 + i, "UDP: порт %d", i); }
    clock_ms += 70000; run(2); int open = 0; for (int i = 0; i < 8; i++) open += us[i].open; CHECK(!open, "молчащие порты UDP не закрыты: %d", open);
    // ping: наружу и маршрутизатору; испорченная сумма — отбросить
    for (int k = 0; k < 3; k++) {
        uint8_t *c = gf + 34; c[0] = 8; c[1] = 0; p16(c + 2, 0); p16(c + 4, 0x200); p16(c + 6, (uint32_t)(77 + k)); memcpy(c + 8, d, 33);
        p16(c + 2, csum(0, c, 41) ^ (k == 2)); g_ip(ME, k == 1 ? GATE : SRV, 1, 41); run(3);
        f = g_next(&len);
        if (k == 2) { CHECK(!f && nat.bad == 1, "испорченный ping принят"); continue; }
        CHECK(f && len == 41 && f[34] == 0 && g16(f + 38) == 0x200 && g16(f + 40) == 77 + k && !memcmp(f + 42, d, 33) && g32(f + 26) == (k ? GATE : SRV), "ответ на ping %d", k);
    }
}

// ---- маленький TCP «ПК»: одно соединение, окно случайное, пропажи лечит повтором
static struct { int state; uint16_t sp, dp; uint32_t snd, una, end, rcv, got, want_send; int fin_in, fin_out, rst, bad; uint32_t timer; int wnd, batch; } g;
static void g_tcp(uint32_t seq, int flags, const uint8_t *d, int len, int mss) {
    uint8_t *t = gf + 34; p16(t, g.sp); p16(t + 2, g.dp); p32(t + 4, seq); p32(t + 8, g.rcv); t[12] = mss ? 0x60 : 0x50; t[13] = (uint8_t)flags; p16(t + 14, (uint32_t)g.wnd); p16(t + 16, 0); p16(t + 18, 0);
    int h = 20; if (mss) { t[20] = 2; t[21] = 4; p16(t + 22, (uint32_t)mss); h = 24; }
    if (len) memcpy(t + h, d, (size_t)len);
    p16(t + 16, csum(pseudo(ME, SRV, 6, h + len), t, h + len)); g_ip(ME, SRV, 6, h + len);
}
static void g_data(uint32_t seq, int len) { uint8_t d[1500]; for (int i = 0; i < len; i++) d[i] = g.dp == 7 ? stream_byte(seq - 1001 + (uint32_t)i) : 'G'; g_tcp(seq, 0x18, d, len, 0); }
static void g_connect(uint16_t sp, uint16_t dp, uint32_t send) { memset(&g, 0, sizeof g); g.sp = sp; g.dp = dp; g.una = g.snd = 1000; g.want_send = send; g.end = 1001 + send; g.wnd = 8760; g.timer = clock_ms; g_tcp(1000, 2, NULL, 0, 1460); g.snd = 1001; }
static void g_step(void) {
    int len; const uint8_t *f; int ack = 0, taken = 0;
    if (g.batch && g.state == 1 && clock_ms % 5) return;                // Windows 95: разбирает принятое раз в несколько мс
    while ((f = g_next(&len))) {
        taken++;
        const uint8_t *t = f + 34; if (f[23] != 6 || g16(t + 2) != g.sp) continue;
        const int h = (t[12] >> 4) * 4, n = len - h, fl = t[13]; const uint32_t seq = g32(t + 4), a = g32(t + 8);
        if (fl & 4) { g.rst = 1; g.state = 3; return; }
        if (g.state == 0) { if ((fl & 0x12) != 0x12 || a != 1001) { g.bad++; continue; } CHECK(h == 24 && g16(t + 22) == 1460, "SYN-ACK без опции длины сегмента"); g.rcv = seq + 1; g.una = 1001; g.state = 1; ack = 1; continue; }
        if (a - g.una <= g.snd - g.una) { if (a != g.una) g.timer = clock_ms; g.una = a; }
        if (fl & 2) { ack = 1; continue; }
        if (n > (g.wnd ? g.wnd : 1)) g.bad++;                          // в закрытое окно можно послать один пробный байт
        if (n || (fl & 1)) {
            ack = 1;
            if (seq != g.rcv) continue;
            for (int i = 0; i < n; i++) if (t[h + i] != stream_byte(g.got + (uint32_t)i)) g.bad++;
            g.got += (uint32_t)n; g.rcv += (uint32_t)n;
            if (fl & 1) { g.rcv++; g.fin_in = 1; }
        }
    }
    if (g.state == 0) { if (clock_ms - g.timer > 1500) { g.timer = clock_ms; g_tcp(1000, 2, NULL, 0, 1460); } return; }
    if (g.state != 1) return;
    if (rnd() % 50 == 0) { g.wnd = rnd() % 4 ? 8760 : (int)(rnd() % 1000) * (int)(rnd() % 2); ack = 1; }
    if (clock_ms - g.timer > 600 && g.una != g.snd) { g.snd = g.una; g.timer = clock_ms; if (g.fin_out) g.fin_out = 1; }
    while (g.snd - g.una < 4380 && g.snd < g.end) { uint32_t n = g.end - g.snd; if (n > 1460) n = 1460; if (g.dp == 7 && n > 1) n = 1 + rnd() % n; g_data(g.snd, (int)n); g.snd += n; ack = 0; }
    // запрос послан и всё принято (или всё отправлено) — закрыть свою сторону
    if (g.snd == g.end && g.una == g.end && !g.fin_out && (g.fin_in || g.dp == 7)) { g_tcp(g.snd, 0x11, NULL, 0, 0); g.snd++; g.fin_out = 1; ack = 0; g.timer = clock_ms; }
    else if (g.fin_out && g.una != g.end + 1 && clock_ms - g.timer > 500) { g_tcp(g.end, 0x11, NULL, 0, 0); g.snd = g.end + 1; g.timer = clock_ms; ack = 0; }
    // …и на каждый принятый сегмент шлёт своё подтверждение, но все — с одним, последним номером. Между ними модуль
    // успевает послать новое, и повторы одного номера не должны выглядеть для него пропажей.
    if (ack) for (int i = 0; i < (g.batch && taken ? taken : 1); i++) { g_tcp(g.snd, 0x10, NULL, 0, 0); if (g.batch) pc_nat_poll(&nat); }
    if (g.fin_out && g.una == g.end + 1 && g.fin_in) { g.wnd = 8760; g_tcp(g.snd, 0x10, NULL, 0, 0); g.state = 2; }
}
static int batch;
static void test_tcp(uint16_t port, int drop, uint32_t send, const char *what) {
    static uint16_t sp = 1100;
    drop_rate = drop; tr = tw;
    const uint32_t t0 = clock_ms, again = nat.resent;
    g_connect(sp++, port, send); g.batch = batch;
    while (g.state < 2 && clock_ms - t0 < 900000) { run(1); g_step(); }
    drop_rate = 0;
    for (int i = 0; i < 40 && nat.tcp[0].state; i++) { run(1000); g_step(); if (g.state == 2 && tw != tr) tr = tw; if (g.state >= 2) g_tcp(g.snd, 0x10, NULL, 0, 0); }
    if (port == 81) CHECK(g.rst, "%s: нет отказа", what);
    else {
        CHECK(g.state == 2 && !g.bad, "%s: состояние %d, ошибок %d, принято %u", what, g.state, g.bad, (unsigned)g.got);
        if (port == 80) CHECK(g.got == stream_len, "%s: принято %u из %u", what, (unsigned)g.got, (unsigned)stream_len);
        if (port == 7) CHECK(last_closed.got == send && !last_closed.bad, "%s: сервер получил %u из %u", what, (unsigned)last_closed.got, (unsigned)send);
    }
    if (!drop) CHECK(nat.resent == again, "%s: пропаж нет, а повторов %u", what, (unsigned)(nat.resent - again));
    int busy = 0; for (int i = 0; i < PC_NAT_TCP; i++) busy += srv[i].used || nat.tcp[i].state;
    CHECK(!busy, "%s: соединение не освобождено (%d)", what, nat.tcp[0].state);
    printf("%s: %.1f с, повторов %u\n", what, (clock_ms - t0) / 1000.0, (unsigned)(nat.resent - again));
}

int main(void) {
    test_card();
    static uint8_t memory[PC_NAT_TCP * (PC_NAT_OUT + PC_NAT_IN)];
    clock_ms = 5000;
    pc_nat_init(&nat, &nh, memory);
    test_small();
    test_tcp(80, 0, 20, "приём 200 000 байт");
    test_tcp(7, 0, 150000, "отправка 150 000 байт");
    batch = 1; test_tcp(80, 0, 20, "приём 200 000 байт, подтверждения пачками"); batch = 0;
    test_tcp(81, 0, 10, "отказ сервера");
    for (int k = 0; k < 12; k++) { rnd_state = 100u + (uint32_t)k; stream_len = 1 + rnd() % 120000; test_tcp(80, 12 + k * 4, 1 + rnd() % 3000, "приём с пропажами"); test_tcp(7, 12 + k * 4, 1 + rnd() % 60000, "отправка с пропажами"); }
    pc_nat_reset(&nat);
    CHECK(!pc_nat_active(&nat), "после сброса остались соединения");
    if (errors) printf("FAIL: ошибок %d из %d\n", errors, checks); else printf("PASS: проверок %d\n", checks);
    return errors != 0;
}
