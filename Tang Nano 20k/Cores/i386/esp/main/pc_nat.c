// Выход сетевой карты ПК в настоящую сеть. Замысел — в pc_nat.h.
#include "pc_nat.h"
#include <string.h>

#define NET_BASE  0x0A000200u           // 10.0.2.0/24
#define NET_MASK  0xFFFFFF00u
#define IP_GUEST  0x0A00020Fu           // 10.0.2.15
#define IP_GATE   0x0A000202u           // 10.0.2.2
#define IP_DNS    0x0A000203u           // 10.0.2.3
#define UDP_IDLE_MS  60000u             // порт UDP без обмена столько — сокет закрываем
#define PING_MS      10000u
#define TCP_IDLE_MS  (2u * 3600 * 1000) // соединение молчит два часа — забываем
#define LINGER_MS    1500u              // ПК закрыл свою сторону и сеть молчит столько — закрываем сокет
#define RTO_MS       500u               // ПК не подтверждает столько — послать ещё раз (дальше срок удваивается)

const uint8_t pc_nat_mac[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};

// Состояния соединения TCP
enum { T_FREE, T_OPENING, T_SYN, T_OPEN };
// T_OPENING — ПК попросил соединение, своё к серверу ещё открывается; T_SYN — открылось, ответили ПК «согласен» и ждём
// его подтверждения; T_OPEN — байты идут. Отдельных состояний закрытия нет, его видно по признакам guest_fin, net_eof
// и fin_sent: стороны закрываются независимо.

#define FIN 0x01
#define SYN 0x02
#define RST 0x04
#define PSH 0x08
#define ACK 0x10

// ------------------------------------------------------------------ байты пакета: старший первым («сетевой порядок»)
static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t g32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void p16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void p32(uint8_t *p, uint32_t v) { p16(p, v >> 16); p16(p + 2, v); }

// Контрольная сумма интернета: складываем слова по 16 бит, переносы — обратно в младшие, ответ — с обратными битами.
// Сумма исправного пакета вместе с его полем суммы даёт 0.
static uint32_t sum_add(uint32_t sum, const uint8_t *p, int len) {
    for (; len > 1; p += 2, len -= 2) sum += g16(p);
    if (len) sum += (uint32_t)p[0] << 8;
    return sum;
}
static uint16_t sum_end(uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}
// У TCP и UDP в сумму входят ещё адреса, номер протокола и длина («псевдозаголовок»).
static uint16_t sum_l4(uint32_t src, uint32_t dst, int proto, const uint8_t *p, int len) {
    uint32_t sum = (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + (uint32_t)proto + (uint32_t)len;
    return sum_end(sum_add(sum, p, len));
}

// ------------------------------------------------------------------ отправка кадров в карту ПК
// Собрать кадр с пакетом IP и отдать его карте. Данные пакета (len байт) уже лежат в pkt + 34.
static void send_ip(pc_nat_t *n, uint32_t src, uint32_t dst, int proto, int len, const uint8_t *mac) {
    uint8_t *f = n->pkt, *ip = f + 14;
    memcpy(f, mac, 6);
    memcpy(f + 6, pc_nat_mac, 6);
    p16(f + 12, 0x0800);
    memset(ip, 0, 20);
    ip[0] = 0x45;                               // версия 4, заголовок 5 слов
    p16(ip + 2, (uint32_t)(20 + len));
    p16(ip + 4, n->ip_id++);
    ip[8] = 64;                                 // время жизни
    ip[9] = (uint8_t)proto;
    p32(ip + 12, src);
    p32(ip + 16, dst);
    p16(ip + 10, sum_end(sum_add(0, ip, 20)));
    n->h.frame(n->h.ctx, f, 34 + len);
}
// Датаграмма UDP к ПК.
static void send_udp(pc_nat_t *n, uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, const uint8_t *data, int len, const uint8_t *mac) {
    uint8_t *u = n->pkt + 34;
    if (len > PC_NAT_MTU - 28) return;          // длиннее кадра: пришлось бы резать на части, старым программам это не нужно
    memmove(u + 8, data, (size_t)len);
    p16(u, sport); p16(u + 2, dport); p16(u + 4, (uint32_t)(8 + len)); p16(u + 6, 0);
    uint16_t s = sum_l4(src, dst, 17, u, 8 + len);
    p16(u + 6, s ? s : 0xFFFF);                 // ноль в поле суммы значит «суммы нет»
    send_ip(n, src, dst, 17, 8 + len, mac);
}
// Сегмент TCP к ПК: байты data уже лежат в pkt + 54 (после заголовка в 20 байт; у SYN там 4 байта опции).
static void send_tcp(pc_nat_t *n, uint32_t src, uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack, int flags, uint32_t wnd, int opt, int len) {
    uint8_t *t = n->pkt + 34;
    p16(t, sport); p16(t + 2, dport); p32(t + 4, seq); p32(t + 8, ack);
    t[12] = (uint8_t)((20 + opt) / 4 << 4);
    t[13] = (uint8_t)flags;
    p16(t + 14, wnd); p16(t + 16, 0); p16(t + 18, 0);
    p16(t + 16, sum_l4(src, n->guest_ip, 6, t, 20 + opt + len));
    send_ip(n, src, n->guest_ip, 6, 20 + opt + len, n->guest_mac);
}

// ------------------------------------------------------------------ ARP: «у кого такой адрес?»
// ПК спрашивает адрес Ethernet соседа. За всю сеть 10.0.2.x, кроме самого ПК, отвечаем мы.
static void arp(pc_nat_t *n, const uint8_t *f, int len) {
    const uint8_t *a = f + 14;
    if (len < 42 || g16(a) != 1 || g16(a + 2) != 0x0800 || g16(a + 6) != 1) return;
    const uint32_t want = g32(a + 24), mine = g32(a + 14);
    if ((want & NET_MASK) != NET_BASE || want == mine || want == IP_GUEST) return;      // свой адрес ПК проверяет так же: молчим
    uint8_t *r = n->pkt;
    memcpy(r, f + 6, 6); memcpy(r + 6, pc_nat_mac, 6); p16(r + 12, 0x0806);
    r += 14;
    p16(r, 1); p16(r + 2, 0x0800); r[4] = 6; r[5] = 4; p16(r + 6, 2);
    memcpy(r + 8, pc_nat_mac, 6); p32(r + 14, want);
    memcpy(r + 18, a + 8, 6); p32(r + 24, mine);
    n->h.frame(n->h.ctx, n->pkt, 42);
}

// ------------------------------------------------------------------ DHCP: ПК просит настройки сети
static void dhcp(pc_nat_t *n, const uint8_t *q, int len) {
    static const uint8_t all[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (len < 244 || q[0] != 1 || g32(q + 236) != 0x63825363) return;
    int type = 0;
    uint32_t want = 0;
    for (int i = 240; i + 1 < len && q[i] != 0xFF; ) {          // опции: номер, длина, данные
        if (q[i] == 0) { i++; continue; }
        const int l = q[i + 1];
        if (i + 2 + l > len) break;
        if (q[i] == 53 && l == 1) type = q[i + 2];
        if (q[i] == 50 && l == 4) want = g32(q + i + 2);
        i += 2 + l;
    }
    if (type != 1 && type != 3 && type != 8) return;            // «кто даст адрес?», «беру этот», «адрес есть, дай остальное»
    if (!want) want = g32(q + 12);
    const int no = type == 3 && want && want != IP_GUEST;       // просит чужой (остался от другой сети) — отказать
    uint8_t *r = n->tmp;
    memset(r, 0, 300);
    r[0] = 2; r[1] = 1; r[2] = 6;
    memcpy(r + 4, q + 4, 4);                                    // номер запроса
    memcpy(r + 10, q + 10, 2);
    if (type == 8) memcpy(r + 12, q + 12, 4);
    else if (!no) p32(r + 16, IP_GUEST);
    p32(r + 20, IP_GATE);
    memcpy(r + 28, q + 28, 16);                                 // адрес Ethernet ПК
    p32(r + 236, 0x63825363);
    uint8_t *o = r + 240;
    *o++ = 53; *o++ = 1; *o++ = no ? 6 : type == 1 ? 2 : 5;     // «отказ», «предлагаю», «твой»
    *o++ = 54; *o++ = 4; p32(o, IP_GATE); o += 4;
    if (!no) {
        if (type != 8) { *o++ = 51; *o++ = 4; p32(o, 86400); o += 4; }      // адрес — на сутки
        *o++ = 1; *o++ = 4; p32(o, NET_MASK); o += 4;
        *o++ = 3; *o++ = 4; p32(o, IP_GATE); o += 4;
        *o++ = 6; *o++ = 4; p32(o, IP_DNS); o += 4;
    }
    *o++ = 0xFF;
    // Адреса у ПК ещё нет — отвечаем «всем».
    send_udp(n, IP_GATE, 67, 0xFFFFFFFFu, 68, r, 300, all);
}

// ------------------------------------------------------------------ DNS: имя → адрес
// Ответ — тот же вопрос, перед ним заголовок с признаком ответа, после него — адрес (если нашёлся).
static void dns_reply(pc_nat_t *n, const pc_nat_name_t *d, int code, uint32_t ip) {
    uint8_t *r = n->tmp;
    int len = d->qlen;
    memcpy(r, d->query, (size_t)len);
    r[2] = (uint8_t)(0x80 | (r[2] & 1)); r[3] = (uint8_t)(0x80 | code);
    p16(r + 4, 1); p16(r + 6, ip ? 1 : 0); p16(r + 8, 0); p16(r + 10, 0);
    if (ip) {
        p16(r + len, 0xC00C); p16(r + len + 2, 1); p16(r + len + 4, 1);     // «имя — как в вопросе», тип «адрес»
        p32(r + len + 6, 300); p16(r + len + 10, 4); p32(r + len + 12, ip); // помнить 5 минут
        len += 16;
    }
    send_udp(n, d->server, d->port, n->guest_ip, d->gport, r, len, n->guest_mac);
}
static void dns(pc_nat_t *n, uint32_t server, uint16_t gport, uint16_t port, const uint8_t *q, int len) {
    char name[256];
    int at = 12, k = 0;
    if (len < 17 || (q[2] & 0x80) || g16(q + 4) != 1) return;
    while (at < len && q[at]) {                                 // имя: длина и буквы каждой части, 0 — конец
        const int l = q[at];
        if (l > 63 || at + 1 + l >= len || k + l + 1 >= (int)sizeof name) return;
        if (k) name[k++] = '.';
        memcpy(name + k, q + at + 1, (size_t)l);
        k += l; at += 1 + l;
    }
    name[k] = 0;
    if (at + 5 > len) return;
    const int type = g16(q + at + 1);
    pc_nat_name_t d;
    d.used = 1; d.gport = gport; d.port = port; d.server = server; d.qlen = at + 5;
    if (d.qlen > (int)sizeof d.query) return;
    memcpy(d.query, q, (size_t)d.qlen);
    if (type != 1 || !k) { dns_reply(n, &d, 0, 0); return; }    // спрашивают не адрес: «такого сведения нет»
    for (int i = 0; i < PC_NAT_NAMES; i++) {                    // тот же вопрос ещё раз — ответ уже ищем
        const pc_nat_name_t *x = &n->name[i];
        if (x->used && x->gport == gport && x->qlen == d.qlen && !memcmp(x->query, d.query, (size_t)d.qlen)) return;
    }
    for (int i = 0; i < PC_NAT_NAMES; i++) if (!n->name[i].used) {
        n->name[i] = d;
        n->h.name_start(n->h.ctx, i, name);
        return;
    }                                                           // мест нет — промолчим, ПК спросит ещё раз
}

// ------------------------------------------------------------------ UDP
static void udp(pc_nat_t *n, uint32_t src, uint32_t dst, const uint8_t *u, int len) {
    if (len < 8) return;
    const uint16_t sport = g16(u), dport = g16(u + 2);
    const int dlen = g16(u + 4) - 8;
    if (dlen < 0 || dlen > len - 8) return;
    if (g16(u + 6) && sum_l4(src, dst, 17, u, dlen + 8)) { n->bad++; return; }
    if (dport == 67) { dhcp(n, u + 8, dlen); return; }
    if (dport == 53 && (dst == IP_DNS || dst == IP_GATE)) { dns(n, dst, sport, dport, u + 8, dlen); return; }
    if ((dst & NET_MASK) == NET_BASE || dst >= 0xE0000000u || (dst & 0xFF) == 0xFF) return;     // «всем» и групповые дальше не идут
    pc_nat_udp_t *slot = NULL;
    for (int i = 0; i < PC_NAT_UDP && !slot; i++) if (n->udp[i].used && n->udp[i].gport == sport) slot = &n->udp[i];
    if (!slot) {
        pc_nat_udp_t *old = &n->udp[0];
        for (int i = 0; i < PC_NAT_UDP && !slot; i++) {
            if (!n->udp[i].used) slot = &n->udp[i];
            else if ((int32_t)(n->udp[i].seen - old->seen) < 0) old = &n->udp[i];
        }
        if (!slot) { slot = old; n->h.udp_close(n->h.ctx, slot->sock); slot->used = 0; }        // все заняты — отдаёт самый давний
        slot->sock = n->h.udp_open(n->h.ctx);
        if (slot->sock < 0) return;
        slot->used = 1; slot->gport = sport;
    }
    slot->seen = n->h.millis(n->h.ctx);
    n->h.udp_send(n->h.ctx, slot->sock, dst, dport, u + 8, dlen);
}

// ------------------------------------------------------------------ ping
static void ping_reply(pc_nat_t *n, uint32_t src, uint16_t id, uint16_t seq, const uint8_t *data, int len) {
    uint8_t *c = n->pkt + 34;
    if (len > PC_NAT_MTU - 28) return;
    memmove(c + 8, data, (size_t)len);
    c[0] = 0; c[1] = 0; p16(c + 2, 0); p16(c + 4, id); p16(c + 6, seq);
    p16(c + 2, sum_end(sum_add(0, c, 8 + len)));
    send_ip(n, src, n->guest_ip, 1, 8 + len, n->guest_mac);
}
static void icmp(pc_nat_t *n, uint32_t dst, const uint8_t *c, int len) {
    if (len < 8 || c[0] != 8) return;                           // только «отзовись»
    if (sum_end(sum_add(0, c, len))) { n->bad++; return; }
    const uint16_t id = g16(c + 4), seq = g16(c + 6);
    if ((dst & NET_MASK) == NET_BASE) {
        if (dst == IP_GATE || dst == IP_DNS) ping_reply(n, dst, id, seq, c + 8, len - 8);
        return;
    }
    const uint32_t now = n->h.millis(n->h.ctx);
    pc_nat_ping_t *slot = &n->ping[0];
    for (int i = 0; i < PC_NAT_PING; i++) {
        if (!n->ping[i].used) { slot = &n->ping[i]; break; }
        if ((int32_t)(n->ping[i].at - slot->at) < 0) slot = &n->ping[i];
    }
    slot->used = 1; slot->ip = dst; slot->id = id; slot->seq = seq; slot->at = now;
    n->h.ping_send(n->h.ctx, dst, id, seq, c + 8, len - 8);
}

// ------------------------------------------------------------------ TCP: кольца байт
static void ring_put(uint8_t *ring, uint32_t cap, uint32_t at, const uint8_t *data, uint32_t len) {
    at %= cap;
    const uint32_t k = len < cap - at ? len : cap - at;
    memcpy(ring + at, data, k);
    memcpy(ring, data + k, len - k);
}
static void ring_get(const uint8_t *ring, uint32_t cap, uint32_t at, uint8_t *data, uint32_t len) {
    at %= cap;
    const uint32_t k = len < cap - at ? len : cap - at;
    memcpy(data, ring + at, k);
    memcpy(data + k, ring, len - k);
}

// ------------------------------------------------------------------ TCP: сторона ПК
static uint32_t window(const pc_nat_tcp_t *t) { return PC_NAT_IN - t->in_len; }
static void tcp_out(pc_nat_t *n, pc_nat_tcp_t *t, uint32_t seq, int flags, int opt, int len) {
    t->wnd_told = (uint16_t)window(t);
    t->ack_due = 0;
    send_tcp(n, t->ip, t->port, t->gport, seq, t->rcv_nxt, flags, t->wnd_told, opt, len);
}
static void tcp_syn_ack(pc_nat_t *n, pc_nat_tcp_t *t) {
    uint8_t *o = n->pkt + 54;
    o[0] = 2; o[1] = 4; p16(o + 2, PC_NAT_MTU - 40);            // опция: «сегменты до 1460 байт»
    tcp_out(n, t, t->snd_una, SYN | ACK, 4, 0);
    t->snd_nxt = t->snd_max = t->snd_una + 1;                   // сам SYN занимает один номер
    t->timer = n->h.millis(n->h.ctx);
}
static void tcp_free(pc_nat_t *n, pc_nat_tcp_t *t) {
    if (t->sock >= 0) n->h.tcp_close(n->h.ctx, t->sock);
    t->sock = -1;
    t->state = T_FREE;
}
static void tcp_abort(pc_nat_t *n, pc_nat_tcp_t *t) {           // «соединения нет»: ПК закроет его у себя сразу
    tcp_out(n, t, t->snd_nxt, RST | ACK, 0, 0);
    tcp_free(n, t);
}
// Послать ПК всё, что он готов принять. 1 — что-то послали.
static int tcp_push(pc_nat_t *n, pc_nat_tcp_t *t) {
    int did = 0;
    if (t->state != T_OPEN) return 0;
    while (n->h.room(n->h.ctx) > 1) {
        const uint32_t flying = t->snd_nxt - t->snd_una;        // послано и не подтверждено
        const uint32_t sent = flying > t->out_len ? t->out_len : flying;    // без номера, который занял FIN
        const uint32_t left = t->out_len - sent;
        if (!left) {
            // Всё послано, и сеть закрылась — закрываем и мы: FIN, он тоже занимает номер.
            if (t->net_eof && !t->fin_sent) {
                tcp_out(n, t, t->snd_nxt, FIN | ACK, 0, 0);
                t->fin_sent = 1;
                t->snd_nxt++;
                if ((int32_t)(t->snd_nxt - t->snd_max) > 0) t->snd_max = t->snd_nxt;
                t->timer = n->h.millis(n->h.ctx);
                did = 1;
            }
            break;
        }
        const uint32_t space = t->snd_wnd > flying ? t->snd_wnd - flying : 0;
        uint32_t len = left < t->mss ? left : t->mss;
        // Огрызки не шлём: ждём, пока у ПК освободится место на целый сегмент (или на всё, что осталось).
        if (space < len) { if (flying || !space) break; len = space; }
        ring_get(t->out, PC_NAT_OUT, t->out_at + sent, n->pkt + 54, len);
        tcp_out(n, t, t->snd_nxt, ACK | (len == left ? PSH : 0), 0, (int)len);
        if (!flying) t->timer = n->h.millis(n->h.ctx);
        t->snd_nxt += len;
        if ((int32_t)(t->snd_nxt - t->snd_max) > 0) t->snd_max = t->snd_nxt;
        did = 1;
    }
    return did;
}

static void tcp(pc_nat_t *n, uint32_t src, uint32_t dst, const uint8_t *s, int len) {
    if (len < 20) return;
    const int head = (s[12] >> 4) * 4;
    if (head < 20 || head > len) return;
    if (sum_l4(src, dst, 6, s, len)) { n->bad++; return; }
    const uint16_t gport = g16(s), port = g16(s + 2);
    uint32_t seq = g32(s + 4);
    const uint32_t ack = g32(s + 8), wnd = g16(s + 14);
    const int flags = s[13];
    const uint8_t *data = s + head;
    int dlen = len - head;

    pc_nat_tcp_t *t = NULL;
    for (int i = 0; i < PC_NAT_TCP && !t; i++) {
        pc_nat_tcp_t *x = &n->tcp[i];
        if (x->state != T_FREE && x->gport == gport && x->port == port && x->ip == dst) t = x;
    }
    if (!t) {
        if (flags & RST) return;
        if ((flags & (SYN | ACK)) != SYN || (dst & NET_MASK) == NET_BASE) {     // не начало соединения или к «маршрутизатору»
            send_tcp(n, dst, port, gport, flags & ACK ? ack : 0, seq + (uint32_t)dlen + (flags & (SYN | FIN) ? 1 : 0),
                     flags & ACK ? RST : RST | ACK, 0, 0, 0);
            return;
        }
        for (int i = 0; i < PC_NAT_TCP && !t; i++) if (n->tcp[i].state == T_FREE) t = &n->tcp[i];
        if (!t) return;                                         // мест нет: ПК повторит SYN через секунду-другую
        uint8_t *out = t->out, *in = t->in;
        const int sock = n->h.tcp_open(n->h.ctx, dst, port);
        if (sock < 0) return;
        memset(t, 0, sizeof *t);
        t->out = out; t->in = in;
        t->state = T_OPENING; t->sock = sock;
        t->ip = dst; t->port = port; t->gport = gport;
        t->rcv_nxt = seq + 1;
        n->isn += 64000 + (n->h.millis(n->h.ctx) & 0xFFF);
        t->snd_una = t->snd_nxt = t->snd_max = n->isn;
        t->snd_wnd = wnd;
        t->mss = 536;                                           // столько — если ПК не сказал иного
        for (int i = 20; i + 1 < head && s[i]; ) {              // опции SYN
            if (s[i] == 1) { i++; continue; }
            if (s[i] == 2 && s[i + 1] == 4 && i + 4 <= head) t->mss = g16(s + i + 2);
            if (s[i + 1] < 2) break;
            i += s[i + 1];
        }
        if (t->mss > PC_NAT_MTU - 40) t->mss = PC_NAT_MTU - 40;
        if (t->mss < 64) t->mss = 64;
        t->rto = RTO_MS;
        t->seen = n->h.millis(n->h.ctx);
        return;                                                 // ответим, когда сервер согласится
    }
    if (flags & RST) { tcp_free(n, t); return; }
    if (flags & SYN) {                                          // ПК повторяет просьбу
        if (t->state == T_SYN) tcp_syn_ack(n, t);
        else if (t->state == T_OPEN) t->ack_due = 1;
        return;
    }
    if (t->state == T_OPENING || !(flags & ACK)) return;
    t->seen = n->h.millis(n->h.ctx);

    // Подтверждения. Номера байт идут по кругу 32 бита, поэтому сравниваем разность. Предел — snd_max, а не snd_nxt:
    // во время повтора ПК вправе подтвердить и то, что получил ещё с первого раза.
    // Несколько подтверждений с одним номером за пропажу не считаем, хотя так принято: Windows 95 разбирает принятое
    // пачкой и отвечает на каждый сегмент одним и тем же последним номером. А пропадать здесь почти нечему — между
    // нами и ПК не провод, а память. Редкую пропажу лечит срок повтора (tcp_poll).
    const uint32_t acked = ack - t->snd_una;
    if (acked <= t->snd_max - t->snd_una) {
        if (t->state == T_SYN) {
            if (acked != 1) return;
            t->snd_una++; t->state = T_OPEN;                    // соединение установлено
        } else if (acked) {
            uint32_t bytes = acked < t->out_len ? acked : t->out_len;
            t->out_at = (t->out_at + bytes) % PC_NAT_OUT;
            t->out_len -= bytes;
            t->snd_una = ack;
            if ((int32_t)(t->snd_nxt - ack) < 0) t->snd_nxt = ack;
            if (acked > bytes) t->fin_sent = 1;                 // лишний номер — это наш FIN: он дошёл
            t->timer = t->seen; t->tries = 0; t->rto = RTO_MS;
        }
        t->snd_wnd = wnd;
    }
    // Байты от ПК. Начало могло уже прийти раньше (повтор) — отбрасываем его.
    if (dlen || (flags & FIN)) {
        const uint32_t old = t->rcv_nxt - seq;
        t->ack_due = 1;
        if (old > (uint32_t)dlen || t->guest_fin) return;       // всё это уже было — или пришло через голову пропавшего
        data += old; dlen -= (int)old;
        uint32_t take = (uint32_t)dlen < window(t) ? (uint32_t)dlen : window(t);
        if (t->net_eof) take = (uint32_t)dlen;                  // слать некуда: сервер закрылся
        else { ring_put(t->in, PC_NAT_IN, t->in_at + t->in_len, data, take); t->in_len += take; }
        t->rcv_nxt += take;
        if ((flags & FIN) && take == (uint32_t)dlen) { t->rcv_nxt++; t->guest_fin = 1; t->talk = t->seen; }
    }
}

// ------------------------------------------------------------------ TCP: сторона сети
static int tcp_poll(pc_nat_t *n, pc_nat_tcp_t *t, uint32_t now) {
    int did = 0;
    if (t->state == T_OPENING) {
        const int r = n->h.tcp_ready(n->h.ctx, t->sock);
        if (!r) return 0;
        if (n->h.room(n->h.ctx) < 1) return 0;
        if (r < 0) { n->refused++; tcp_abort(n, t); return 1; }
        t->state = T_SYN;
        tcp_syn_ack(n, t);
        return 1;
    }
    // Из сети: столько, сколько влезет в кольцо.
    if (!t->net_eof && t->out_len < PC_NAT_OUT) {
        const uint32_t at = (t->out_at + t->out_len) % PC_NAT_OUT;
        uint32_t cap = PC_NAT_OUT - t->out_len;
        if (cap > PC_NAT_OUT - at) cap = PC_NAT_OUT - at;       // до конца кольца; остальное — в следующий раз
        if (cap > 4096) cap = 4096;
        const int got = n->h.tcp_recv(n->h.ctx, t->sock, t->out + at, (int)cap);
        if (got > 0) { t->out_len += (uint32_t)got; t->seen = t->talk = now; did = 1; }
        else if (got < 0) { t->net_eof = 1; did = 1; }
    }
    // В сеть.
    if (t->in_len) {
        uint32_t len = t->in_len < PC_NAT_IN - t->in_at ? t->in_len : PC_NAT_IN - t->in_at;
        const int sent = t->net_eof ? (int)len : n->h.tcp_send(n->h.ctx, t->sock, t->in + t->in_at, (int)len);
        if (sent > 0) {
            t->in_at = (t->in_at + (uint32_t)sent) % PC_NAT_IN;
            t->in_len -= (uint32_t)sent;
            t->talk = now;
            did = 1;
            if (window(t) >= t->wnd_told + 2u * t->mss) t->ack_due = 1;          // место появилось — сказать ПК
        } else if (sent < 0) t->net_eof = 1;
    }
    // ПК закрыл свою сторону. Закрыть у сокета одну только отправку прошивка не даёт, поэтому ждём, пока сеть
    // договорит: замолчала — закрываем целиком.
    if (t->guest_fin && !t->net_eof && !t->in_len && !t->out_len && now - t->talk > LINGER_MS) { t->net_eof = 1; did = 1; }
    if (t->net_eof && t->sock >= 0 && !t->in_len) { n->h.tcp_close(n->h.ctx, t->sock); t->sock = -1; }

    did |= tcp_push(n, t);
    // Подтверждения ПК нет слишком долго — повторить с первого неподтверждённого байта, срок каждый раз вдвое больше.
    const uint32_t flying = t->snd_nxt - t->snd_una;
    if ((flying || (t->out_len && !t->snd_wnd)) && now - t->timer > t->rto && n->h.room(n->h.ctx) > 1) {
        if (++t->tries > 8) { tcp_abort(n, t); return 1; }
        t->timer = now;
        t->rto = t->rto < 8000 ? t->rto * 2 : 8000;
        if (t->state == T_SYN) { t->snd_nxt = t->snd_una; tcp_syn_ack(n, t); n->resent++; }
        else if (flying) { t->snd_nxt = t->snd_una; t->fin_sent = 0; n->resent++; if (!t->snd_wnd) t->snd_wnd = 1; tcp_push(n, t); }
        else { t->snd_wnd = 1; tcp_push(n, t); t->snd_wnd = 0; t->tries = 0; }  // окно ПК закрыто: пробный байт, ответ скажет, не открылось ли
        did = 1;
    }
    if (t->ack_due && n->h.room(n->h.ctx) > 0 && t->state == T_OPEN) { tcp_out(n, t, t->snd_nxt, ACK, 0, 0); did = 1; }
    // Обе стороны закрылись, и ПК подтвердил наш FIN — конец.
    if (t->fin_sent && t->guest_fin && t->snd_nxt == t->snd_una) { tcp_free(n, t); return 1; }
    if (now - t->seen > (t->net_eof ? 60000u : TCP_IDLE_MS)) { tcp_abort(n, t); return 1; }
    return did;
}

// ------------------------------------------------------------------ кадр от ПК и общий опрос
void pc_nat_guest(pc_nat_t *n, const uint8_t *f, int len) {
    if (len < 34) return;
    const int type = g16(f + 12);
    memcpy(n->guest_mac, f + 6, 6);
    if (type == 0x0806) { arp(n, f, len); return; }
    if (type != 0x0800) return;
    const uint8_t *ip = f + 14;
    const int head = (ip[0] & 15) * 4, total = g16(ip + 2);
    if (ip[0] >> 4 != 4 || head < 20 || total < head || total > len - 14) return;
    if (sum_end(sum_add(0, ip, head))) { n->bad++; return; }
    if (g16(ip + 6) & 0x3FFF) return;                           // часть разрезанного пакета: не собираем
    const uint32_t src = g32(ip + 12), dst = g32(ip + 16);
    if ((src & NET_MASK) == NET_BASE) n->guest_ip = src;
    const uint8_t *data = ip + head;
    const int dlen = total - head;
    if (ip[9] == 6) tcp(n, src, dst, data, dlen);
    else if (ip[9] == 17) udp(n, src, dst, data, dlen);
    else if (ip[9] == 1) icmp(n, dst, data, dlen);
}

int pc_nat_poll(pc_nat_t *n) {
    const uint32_t now = n->h.millis(n->h.ctx);
    int did = 0;
    for (int i = 0; i < PC_NAT_TCP; i++) if (n->tcp[i].state != T_FREE) did |= tcp_poll(n, &n->tcp[i], now);
    for (int i = 0; i < PC_NAT_UDP; i++) {
        pc_nat_udp_t *u = &n->udp[i];
        if (!u->used) continue;
        while (n->h.room(n->h.ctx) > 1) {
            uint32_t ip; uint16_t port;
            const int len = n->h.udp_recv(n->h.ctx, u->sock, &ip, &port, n->tmp, sizeof n->tmp);
            if (len < 0) break;
            send_udp(n, ip, port, n->guest_ip, u->gport, n->tmp, len, n->guest_mac);
            u->seen = now; did = 1;
        }
        if (now - u->seen > UDP_IDLE_MS) { n->h.udp_close(n->h.ctx, u->sock); u->used = 0; }
    }
    int waiting = 0;
    for (int i = 0; i < PC_NAT_PING; i++) {
        if (n->ping[i].used && now - n->ping[i].at > PING_MS) n->ping[i].used = 0;
        waiting |= n->ping[i].used;
    }
    while (waiting && n->h.room(n->h.ctx) > 1) {
        uint32_t ip; uint16_t id, seq;
        const int len = n->h.ping_recv(n->h.ctx, &ip, &id, &seq, n->tmp, sizeof n->tmp);
        if (len < 0) break;
        for (int i = 0; i < PC_NAT_PING; i++) {
            pc_nat_ping_t *p = &n->ping[i];
            if (p->used && p->id == id && p->seq == seq) { p->used = 0; ping_reply(n, ip, id, seq, n->tmp, len); break; }
        }
        did = 1;
    }
    for (int i = 0; i < PC_NAT_NAMES; i++) {
        uint32_t ip = 0;
        if (!n->name[i].used || n->h.room(n->h.ctx) < 1) continue;
        const int r = n->h.name_ready(n->h.ctx, i, &ip);
        if (!r) continue;
        dns_reply(n, &n->name[i], r > 0 ? 0 : 3, r > 0 ? ip : 0);           // 3 — «такого имени нет»
        n->name[i].used = 0;
        did = 1;
    }
    return did;
}

int pc_nat_active(const pc_nat_t *n) {
    for (int i = 0; i < PC_NAT_TCP; i++) if (n->tcp[i].state != T_FREE) return 1;
    for (int i = 0; i < PC_NAT_UDP; i++) if (n->udp[i].used) return 1;
    for (int i = 0; i < PC_NAT_PING; i++) if (n->ping[i].used) return 1;
    for (int i = 0; i < PC_NAT_NAMES; i++) if (n->name[i].used) return 1;
    return 0;
}

void pc_nat_reset(pc_nat_t *n) {
    for (int i = 0; i < PC_NAT_TCP; i++) if (n->tcp[i].state != T_FREE) tcp_free(n, &n->tcp[i]);
    for (int i = 0; i < PC_NAT_UDP; i++) { if (n->udp[i].used) n->h.udp_close(n->h.ctx, n->udp[i].sock); n->udp[i].used = 0; }
    for (int i = 0; i < PC_NAT_PING; i++) n->ping[i].used = 0;
    for (int i = 0; i < PC_NAT_NAMES; i++) n->name[i].used = 0;
}

void pc_nat_init(pc_nat_t *n, const pc_nat_host_t *h, uint8_t *memory) {
    memset(n, 0, sizeof *n);
    n->h = *h;
    n->guest_ip = IP_GUEST;
    n->isn = 0x10000000u + h->millis(h->ctx) * 250;
    for (int i = 0; i < PC_NAT_TCP; i++) {
        n->tcp[i].sock = -1;
        n->tcp[i].out = memory; memory += PC_NAT_OUT;
        n->tcp[i].in = memory; memory += PC_NAT_IN;
    }
}
