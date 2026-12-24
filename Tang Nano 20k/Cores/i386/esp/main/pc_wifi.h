/* SPDX-License-Identifier: GPL-3.0-or-later
 * Сеть ПК 386 через Wi-Fi платы (23.12.2026). Включается в app.c, как и pc_audio.h.
 *
 * КТО ЧТО ДЕЛАЕТ
 *   worker (app.c, ядро 0) — обслуживает порты ПК. Сетевая карта (pc_net.c) работает в ней же. Ждать сеть этой
 *       задаче нельзя: пока она ждёт, стоит процессор ПК. Поэтому кадры она только кладёт в очередь и берёт из очереди.
 *   net_task (ядро 1) — «сеть в коробке» (pc_nat.c): разбирает кадры ПК, держит соединения. Ни одна её функция не
 *       ждёт. Приоритет — как у задачи прошивки, которая отвечает Evo: выше нельзя, та осталась бы без времени.
 *   net_helper (ядро 1, 4 штуки) — то, что умеет только ждать: открыть соединение (до 5 с), найти адрес по имени,
 *       отправить кусок, когда сервер не успевает читать. Помощник берёт любое невыполненное дело из списка.
 *       Создаются при первом обращении ПК к сети: кому сеть не нужна, у того они памяти не занимают.
 *
 * СОЕДИНЕНИЯ TCP — функциями прошивки sock_* (их пять на приложение). UDP и ping — прямо через lwIP, библиотеку
 * сети внутри прошивки: функции прошивки для UDP помнят один адрес на сокет, а программа ПК шлёт с одного порта кому
 * угодно; ping прошивка не даёт вовсе.
 */
#include "pc_net.h"
#include "pc_nat.h"

/* То немногое, что нужно из lwIP. Загрузчик прошивки находит эти функции по именам. */
struct net_addr { uint8_t len, family; uint16_t port; uint32_t ip; uint8_t zero[8]; };      /* sockaddr_in в lwIP */
extern int lwip_socket(int domain, int type, int protocol);
extern int lwip_sendto(int s, const void *data, size_t size, int flags, const struct net_addr *to, uint32_t tolen);
extern int lwip_recvfrom(int s, void *mem, size_t len, int flags, struct net_addr *from, uint32_t *fromlen);
extern int close(int fd);
#define NET_AF_INET   2
#define NET_DGRAM     2
#define NET_RAW       3
#define NET_ICMP      1
#define NET_DONTWAIT  0x08          /* MSG_DONTWAIT: нечего читать или некуда писать — вернуться сразу */

#define NET_CORE      0x08020000u   /* ядро ПЛИС, с которого есть буфер сетевой карты */
#define NET_Q_OUT     16            /* кадров в очереди от ПК */
#define NET_Q_IN      24            /* и к ПК */
#define NET_SLOT      1536          /* место под кадр: 2 байта длины и сам кадр */
#define NET_TX        4096          /* кусок, который помощник отправляет за раз */
#define NET_HELPERS   4
#define NET_OPEN_MS   5000          /* сервер не отвечает — отказ ПК */

/* Очередь кадров между двумя задачами: одна только кладёт (двигает w), другая только берёт (двигает r) — замок не нужен. */
typedef struct { uint8_t *mem; unsigned size; volatile unsigned r, w; } net_queue_t;
static uint8_t *nq_put(net_queue_t *q) { return q->w - q->r >= q->size ? NULL : q->mem + (q->w % q->size) * NET_SLOT; }
static uint8_t *nq_get(net_queue_t *q) { return q->w == q->r ? NULL : q->mem + (q->r % q->size) * NET_SLOT; }
static void nq_step(volatile unsigned *at) { __sync_synchronize(); *at = *at + 1; }       /* сначала кадр в памяти, потом номер */
static int nq_push(net_queue_t *q, const uint8_t *frame, int len)
{
    uint8_t *p = nq_put(q);
    if (!p || len <= 0 || len > NET_SLOT - 2) return 0;
    p[0] = (uint8_t)len; p[1] = (uint8_t)(len >> 8);
    memcpy(p + 2, frame, (size_t)len);
    nq_step(&q->w);
    return 1;
}

enum { NC_FREE, NC_OPEN, NC_READY, NC_BAD };        /* соединение: места нет — открыть — есть — оборвалось */
typedef struct {
    uint8_t state, busy, closing;       /* busy — с ним сейчас занят помощник; closing — ПК уже закрыл, убрать, когда освободится */
    int sock;
    uint32_t ip; uint16_t port;
    int tx_len;                         /* байт в tx ждут отправки */
    uint8_t *tx;
} net_conn_t;
typedef struct { uint8_t want, busy; int result; uint32_t ip; uint32_t job; char name[256]; } net_name_t;

static pc_net_t *net_card;              /* NULL — сети нет (не хватило памяти) */
static pc_nat_t *net_nat;
static uint8_t *net_memory;             /* одним куском: очереди, кольца соединений, куски на отправку */
static net_queue_t net_out, net_in;     /* от ПК и к ПК */
static net_conn_t net_conn[PC_NAT_TCP];
static net_name_t net_name[PC_NAT_NAMES];
static int net_udp[PC_NAT_UDP], net_icmp = -1;
static void *net_lock, *net_wake, *net_job;
static volatile int net_done = 1, net_helpers_on, net_restart, net_live;    /* net_live: ПК работает, карта на месте */
static volatile int net_helpers_done;
static uint32_t net_lost;

/* ---------------------------------------------------------------- помощники: всё, что ждёт */
static void net_ip_text(char *out, uint32_t ip)
{
    snprintf(out, 16, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)(ip >> 16 & 255), (unsigned)(ip >> 8 & 255), (unsigned)(ip & 255));
}
/* Числа через разделитель: «192.168.1.5» (base 10) или «a0:b1:…» (base 16). Сколько прочитано. */
static int net_numbers(const char *s, unsigned base, unsigned *out, int cap)
{
    int n = 0;
    for (; *s && n < cap; n++) {
        unsigned v = 0;
        for (; *s && *s != '.' && *s != ':'; s++) v = v * base + (*s <= '9' ? (unsigned)(*s - '0') : (unsigned)((*s | 32) - 'a' + 10));
        out[n] = v;
        if (*s) s++;
    }
    return n;
}
/* Убрать соединение: звать под замком, когда помощник с ним не занят. Возвращает сокет, который надо закрыть. */
static int net_conn_drop(net_conn_t *c)
{
    const int sock = c->sock;
    c->state = NC_FREE; c->closing = 0; c->tx_len = 0; c->sock = -1;
    return sock;
}
static int net_help_once(void)
{
    char text[16];
    core->mutex_lock(net_lock);
    for (int i = 0; i < PC_NAT_TCP; i++) {
        net_conn_t *c = &net_conn[i];
        if (c->busy || !(c->state == NC_OPEN || (c->state == NC_READY && c->tx_len > 0))) continue;
        c->busy = 1;
        const int opening = c->state == NC_OPEN, len = c->tx_len;
        core->mutex_unlock(net_lock);
        core->signal_give(net_job);             /* дел может быть несколько: разбудить следующего */
        int ok, sock = c->sock;
        if (opening) {
            net_ip_text(text, c->ip);
            sock = core->sock_open(0, text, c->port, NET_OPEN_MS);
            ok = sock >= 0;
        } else {
            ok = core->sock_send(sock, c->tx, (uint32_t)len) == ZM_OK;
        }
        core->mutex_lock(net_lock);
        c->busy = 0;
        c->tx_len = 0;
        c->sock = sock;
        c->state = ok ? NC_READY : NC_BAD;
        const int drop = c->closing ? net_conn_drop(c) : -1;
        core->mutex_unlock(net_lock);
        if (drop >= 0) core->sock_close(drop);
        core->signal_give(net_wake);
        return 1;
    }
    for (int i = 0; i < PC_NAT_NAMES; i++) {
        net_name_t *n = &net_name[i];
        if (n->busy || !n->want) continue;
        char name[sizeof n->name];
        memcpy(name, n->name, sizeof name);
        const uint32_t job = n->job;
        n->busy = 1; n->want = 0;
        core->mutex_unlock(net_lock);
        core->signal_give(net_job);
        unsigned a[4];
        const int ok = core->net_resolve(name, text) == ZM_OK && net_numbers(text, 10, a, 4) == 4;
        core->mutex_lock(net_lock);
        n->busy = 0;
        if (n->job == job) { n->ip = ok ? a[0] << 24 | a[1] << 16 | a[2] << 8 | a[3] : 0; n->result = ok ? 1 : -1; }     /* иначе место уже занял новый вопрос */
        core->mutex_unlock(net_lock);
        core->signal_give(net_wake);
        return 1;
    }
    core->mutex_unlock(net_lock);
    return 0;
}
static void net_helper(void *arg)
{
    (void)arg;
    while (running) if (!net_help_once()) core->signal_wait(net_job, 200);
    core->mutex_lock(net_lock);
    net_helpers_done++;
    core->mutex_unlock(net_lock);
}
static void net_ask_help(void)
{
    if (!net_helpers_on)
        for (int i = 0; i < NET_HELPERS; i++) {
            /* Стек — сразу в PSRAM: внутренняя память нужна самой Wi-Fi. Флеш помощники не трогают. */
            if (core->task_start(net_helper, NULL, 6144u | ZM_TASK_STACK_PSRAM | ZM_TASK_STACK_PSRAM_FIRST, 1, 1) != ZM_OK) break;
            net_helpers_on++;
        }
    core->signal_give(net_job);
}

/* ---------------------------------------------------------------- функции для pc_nat.c */
static uint32_t nh_millis(void *ctx) { (void)ctx; return core->millis(); }
static int nh_room(void *ctx) { (void)ctx; return (int)(net_in.size - (net_in.w - net_in.r)); }
static void nh_frame(void *ctx, const uint8_t *data, int len)
{
    (void)ctx;
    if (nq_push(&net_in, data, len)) core->signal_give(wake); else net_lost++;
}
static int nh_tcp_open(void *ctx, uint32_t ip, uint16_t port)
{
    (void)ctx;
    int h = -1;
    core->mutex_lock(net_lock);
    for (int i = 0; i < PC_NAT_TCP && h < 0; i++) if (net_conn[i].state == NC_FREE && !net_conn[i].busy) h = i;
    if (h >= 0) {
        net_conn_t *c = &net_conn[h];
        c->ip = ip; c->port = port; c->sock = -1; c->tx_len = 0; c->closing = 0; c->state = NC_OPEN;
    }
    core->mutex_unlock(net_lock);
    if (h >= 0) net_ask_help();
    return h;
}
static int nh_tcp_ready(void *ctx, int h)
{
    (void)ctx;
    const int s = net_conn[h].state;
    return s == NC_READY ? 1 : s == NC_BAD ? -1 : 0;
}
static int nh_tcp_send(void *ctx, int h, const uint8_t *data, int len)
{
    (void)ctx;
    net_conn_t *c = &net_conn[h];
    if (c->state != NC_READY) return -1;
    if (c->tx_len > 0) return 0;                    /* прошлый кусок ещё уходит */
    if (len > NET_TX) len = NET_TX;
    memcpy(c->tx, data, (size_t)len);
    core->mutex_lock(net_lock);
    c->tx_len = len;
    core->mutex_unlock(net_lock);
    net_ask_help();
    return len;
}
static int nh_tcp_recv(void *ctx, int h, uint8_t *data, int cap)
{
    (void)ctx;
    return net_conn[h].state == NC_READY ? core->sock_recv(net_conn[h].sock, data, (uint32_t)cap, 0) : -1;
}
static void nh_tcp_close(void *ctx, int h)
{
    (void)ctx;
    net_conn_t *c = &net_conn[h];
    int sock = -1;
    core->mutex_lock(net_lock);
    const int later = c->busy || (c->state == NC_READY && c->tx_len > 0);
    if (later) c->closing = 1;                      /* помощник занят сокетом или последний кусок ещё не ушёл — закроет он */
    else sock = net_conn_drop(c);
    core->mutex_unlock(net_lock);
    if (sock >= 0) core->sock_close(sock);
    if (later) core->signal_give(net_job);
}

static struct net_addr net_to(uint32_t ip, uint16_t port)
{
    struct net_addr a = {sizeof a, NET_AF_INET, __builtin_bswap16(port), __builtin_bswap32(ip), {0}};     /* в пакете — старшим байтом вперёд */
    return a;
}
static int nh_udp_open(void *ctx)
{
    (void)ctx;
    for (int i = 0; i < PC_NAT_UDP; i++) if (net_udp[i] < 0) {
        net_udp[i] = lwip_socket(NET_AF_INET, NET_DGRAM, 0);
        return net_udp[i] < 0 ? -1 : i;
    }
    return -1;
}
static void nh_udp_send(void *ctx, int h, uint32_t ip, uint16_t port, const uint8_t *data, int len)
{
    (void)ctx;
    const struct net_addr a = net_to(ip, port);
    lwip_sendto(net_udp[h], data, (size_t)len, NET_DONTWAIT, &a, sizeof a);
}
static int nh_udp_recv(void *ctx, int h, uint32_t *ip, uint16_t *port, uint8_t *data, int cap)
{
    (void)ctx;
    struct net_addr a = {0};
    uint32_t al = sizeof a;
    const int n = lwip_recvfrom(net_udp[h], data, (size_t)cap, NET_DONTWAIT, &a, &al);
    if (n < 0) return -1;
    *ip = __builtin_bswap32(a.ip); *port = __builtin_bswap16(a.port);
    return n;
}
static void nh_udp_close(void *ctx, int h) { (void)ctx; if (net_udp[h] >= 0) close(net_udp[h]); net_udp[h] = -1; }

/* ping: пакет ICMP собираем сами. Номер (id) — тот, что выбрал ПК; чужие ответы отсеет pc_nat.c. */
static uint16_t net_sum(const uint8_t *d, int len)
{
    uint32_t s = 0;
    for (int i = 0; i < len; i++) s += i & 1 ? d[i] : (uint32_t)d[i] << 8;
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}
static uint8_t net_ping_buf[PC_NAT_FRAME];
static void nh_ping_send(void *ctx, uint32_t ip, uint16_t id, uint16_t seq, const uint8_t *data, int len)
{
    (void)ctx;
    if (net_icmp < 0) net_icmp = lwip_socket(NET_AF_INET, NET_RAW, NET_ICMP);
    if (net_icmp < 0 || len > (int)sizeof net_ping_buf - 8) return;
    uint8_t *p = net_ping_buf;
    const uint8_t head[8] = {8, 0, 0, 0, (uint8_t)(id >> 8), (uint8_t)id, (uint8_t)(seq >> 8), (uint8_t)seq};
    memcpy(p, head, 8);
    memcpy(p + 8, data, (size_t)len);
    const uint16_t sum = net_sum(p, 8 + len);
    p[2] = (uint8_t)(sum >> 8); p[3] = (uint8_t)sum;
    const struct net_addr a = net_to(ip, 0);
    lwip_sendto(net_icmp, p, (size_t)len + 8, NET_DONTWAIT, &a, sizeof a);
}
static int nh_ping_recv(void *ctx, uint32_t *ip, uint16_t *id, uint16_t *seq, uint8_t *data, int cap)
{
    (void)ctx;
    while (net_icmp >= 0) {
        struct net_addr a = {0};
        uint32_t al = sizeof a;
        uint8_t *p = net_ping_buf;
        const int n = lwip_recvfrom(net_icmp, p, sizeof net_ping_buf, NET_DONTWAIT, &a, &al);
        if (n < 0) break;
        const int head = (p[0] & 15) * 4;           /* сырой сокет отдаёт пакет вместе с заголовком IP */
        if (n < head + 8 || p[head] != 0) continue; /* 0 — ответ на ping; остальное не нам */
        *ip = __builtin_bswap32(a.ip);
        *id = (uint16_t)(p[head + 4] << 8 | p[head + 5]);
        *seq = (uint16_t)(p[head + 6] << 8 | p[head + 7]);
        const int len = n - head - 8 < cap ? n - head - 8 : cap;
        memcpy(data, p + head + 8, (size_t)len);
        return len;
    }
    return -1;
}
static void nh_name_start(void *ctx, int slot, const char *name)
{
    (void)ctx;
    net_name_t *n = &net_name[slot];
    core->mutex_lock(net_lock);
    snprintf(n->name, sizeof n->name, "%s", name);
    n->job++; n->result = 0; n->want = 1;
    core->mutex_unlock(net_lock);
    net_ask_help();
}
static int nh_name_ready(void *ctx, int slot, uint32_t *ip)
{
    (void)ctx;
    core->mutex_lock(net_lock);
    const int r = net_name[slot].result;
    *ip = net_name[slot].ip;
    core->mutex_unlock(net_lock);
    return r;
}

/* ---------------------------------------------------------------- сама задача сети */
static void net_task(void *arg)
{
    (void)arg;
    int passes = 0;
    while (running) {
        if (net_restart || !net_live) {             /* ПК перезапущен или остановлен: старые соединения — закрыть */
            net_out.r = net_out.w;                  /* кадры прошлой жизни — выбросить */
            pc_nat_reset(net_nat);
            net_restart = 0;
            if (!net_live) { core->signal_wait(net_wake, 200); continue; }
        }
        int did = 0;
        for (uint8_t *p; did < NET_Q_OUT && (p = nq_get(&net_out)); did++) {
            pc_nat_guest(net_nat, p + 2, p[0] | p[1] << 8);
            nq_step(&net_out.r);
        }
        did += pc_nat_poll(net_nat);
        /* Соединений нет — спим, пока ПК не пришлёт кадр. Есть — заглядываем в сокеты раз в 2 мс; а пока данные
         * идут потоком, через каждые 8 проходов отдаём такт задаче прошивки с тем же приоритетом. */
        if (!did) { core->signal_wait(net_wake, pc_nat_active(net_nat) ? 2 : 200); passes = 0; }
        else if (++passes >= 8) { core->delay(1); passes = 0; }
    }
    pc_nat_reset(net_nat);
    if (net_icmp >= 0) close(net_icmp);
    net_icmp = -1;
    net_done = 1;
}

/* Кадр, который отправила карта ПК (зовёт pc_net.c из задачи worker). */
static void net_from_pc(void *ctx, const uint8_t *frame, int len)
{
    (void)ctx;
    if (nq_push(&net_out, frame, len)) core->signal_give(net_wake); else net_lost++;
}
/* Кадры к ПК — в кольцо карты, пока в нём есть место. Звать из worker. 1 — что-то положено. */
static int net_to_pc(void)
{
    int did = 0;
    if (!net_live) return 0;
    for (uint8_t *p; (p = nq_get(&net_in)); did = 1) {
        const int len = p[0] | p[1] << 8;
        if (!pc_net_room(net_card, len)) break;
        pc_net_rx(net_card, p + 2, len);
        nq_step(&net_in.r);
    }
    return did;
}

/* Память и задача — один раз за работу слоя. Нет памяти — ПК работает без сети. */
static void net_start(void)
{
    /* В ядре 0.1 второго буфера нет: порт данных карты попал бы в буфер диска. Со старым ядром ПК — без сети. */
    if (core_version < NET_CORE) { core->log("i386: this I386.BIN is older than 0.2 - no network card"); return; }
    if (!net_memory) {
        const uint32_t queues = (NET_Q_OUT + NET_Q_IN) * NET_SLOT, rings = PC_NAT_TCP * (PC_NAT_OUT + PC_NAT_IN), tx = PC_NAT_TCP * NET_TX;
        net_memory = core->alloc(queues + rings + tx + sizeof(pc_net_t) + sizeof(pc_nat_t), ZM_MEM_PSRAM);
        if (!net_memory) { core->log("i386: no memory for the network"); return; }
        uint8_t *p = net_memory;
        pc_net_t *card = (pc_net_t *)p; p += sizeof(pc_net_t);          /* размеры обеих структур кратны 4 */
        net_nat = (pc_nat_t *)p; p += sizeof(pc_nat_t);
        net_out = (net_queue_t){p, NET_Q_OUT, 0, 0}; p += NET_Q_OUT * NET_SLOT;
        net_in = (net_queue_t){p, NET_Q_IN, 0, 0}; p += NET_Q_IN * NET_SLOT;
        const pc_nat_host_t host = {NULL, nh_millis, nh_room, nh_frame, nh_tcp_open, nh_tcp_ready, nh_tcp_send, nh_tcp_recv, nh_tcp_close,
                                    nh_udp_open, nh_udp_send, nh_udp_recv, nh_udp_close, nh_ping_send, nh_ping_recv, nh_name_start, nh_name_ready};
        pc_nat_init(net_nat, &host, p); p += rings;
        for (int i = 0; i < PC_NAT_TCP; i++, p += NET_TX) { net_conn[i].tx = p; net_conn[i].sock = -1; }
        for (int i = 0; i < PC_NAT_UDP; i++) net_udp[i] = -1;
        net_lock = core->mutex_create(); net_wake = core->signal_create(); net_job = core->signal_create();
        net_done = 0;
        if (!net_lock || !net_wake || !net_job ||
            core->task_start(net_task, NULL, 6144u | ZM_TASK_STACK_PSRAM | ZM_TASK_STACK_PSRAM_FIRST, 1, 1) != ZM_OK) {
            net_done = 1;
            core->log("i386: no memory for the network task");
            return;
        }
        net_card = card;
    }
    if (!net_card) return;
    /* Адрес карты — свой у каждой платы: берём адрес Wi-Fi ESP и помечаем «назначен местным» (бит 1 первого байта). */
    char ssid[33] = "", ip[16] = "", text[18] = "";
    uint8_t mac[6] = {0x02, 0x56, 0x44, 0x34, 0x38, 0x36};
    unsigned m[6];
    const int online = core->wifi_info(ssid, ip, text) == ZM_OK;
    if (online && net_numbers(text, 16, m, 6) == 6)
        for (int i = 0; i < 6; i++) mac[i] = (uint8_t)(i ? m[i] : (m[0] | 2) & 0xFE);
    net_in.r = net_in.w;
    net_restart = 1;                            /* и соединения прошлого пуска, если остались */
    pc_machine_net(&machine, net_card, mac, net_from_pc, NULL);
    net_live = 1;
    core->log("i386: network: NE2000 at 300h, IRQ 3, the PC gets 10.0.2.15 by DHCP; Wi-Fi %s", online ? "is connected" : "is NOT connected");
}
/* ПК перезапущен (из worker). */
static void net_reset(void)
{
    if (!net_live) return;
    net_restart = 1;
    core->signal_give(net_wake);
    while (net_restart && running && !net_done) core->delay(1);         /* задача закрыла старое — новых кадров прежнего ПК не будет */
    net_in.r = net_in.w;
    pc_net_reset(net_card);
}
/* Ядро уходит (из worker): соединения закрыть, итог — в журнал. */
static void net_leave(void)
{
    if (!net_live) return;          /* сети и не было */
    net_live = 0;
    core->signal_give(net_wake);
    core->log("i386: network: %u frames sent, %u received, %u dropped; %u resent, %u refused",
              (unsigned)net_card->sent, (unsigned)net_card->received, (unsigned)(net_card->dropped + net_lost), (unsigned)net_nat->resent, (unsigned)net_nat->refused);
}
static int net_finished(void) { return net_done && net_helpers_done >= net_helpers_on; }
