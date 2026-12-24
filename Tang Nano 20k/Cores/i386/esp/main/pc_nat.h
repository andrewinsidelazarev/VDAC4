// Выход сетевой карты ПК в настоящую сеть (23.12.2026).
//
// ЗАДАЧА. Карта NE2000 (pc_net.c) отдаёт и принимает кадры Ethernet. Отправить их в Wi-Fi как есть нельзя: точка
// доступа принимает от ESP кадры только с адресом самой ESP. Да и прошивка даёт слою не «провод», а готовые
// соединения (сокеты): «открой TCP к такому-то адресу, пошли байты, прими байты».
//
// РЕШЕНИЕ — «сеть в коробке», как в QEMU и VirtualBox. Для ПК мы изображаем маленькую домашнюю сеть 10.0.2.0/24:
//   10.0.2.15 — сам ПК (адрес он получает по DHCP, настраивать ничего не надо);
//   10.0.2.2  — «маршрутизатор»;  10.0.2.3 — «сервер имён» (DNS).
// Обоих изображает этот модуль. ПК шлёт пакеты маршрутизатору, а модуль разбирает их и повторяет то же самое
// сокетами ESP:
//   TCP  — ПК просит соединение (SYN) → открываем своё к тому же адресу. Дальше стоим посередине: байты от ПК
//          подтверждаем и передаём в сокет, байты из сокета раскладываем по сегментам и ждём подтверждений от ПК;
//   UDP  — каждому порту ПК свой сокет UDP; ответы с него возвращаются на тот же порт;
//   ping — отправляем свой, ответ возвращаем с номерами, которые выбрал ПК;
//   DNS  — вопрос «адрес такого-то имени» решает сама ESP;  DHCP и ARP — отвечаем сами.
// Извне к ПК обратиться нельзя: снаружи виден только адрес ESP. Для чтения сайтов, FTP (пассивного), почты и игр
// «клиентом» этого достаточно.
//
// УСТРОЙСТВО. Модуль не знает ни про FreeRTOS, ни про lwIP: всё, что ему нужно снаружи, — таблица функций
// pc_nat_host_t, и ни одна из них не ждёт. Поэтому он целиком проверяется на ПК (tests/net_host.c), а в быстром
// эмуляторе (sim/pc_fast.cpp) ходит в сеть через сокеты Windows. В слое ESP он живёт в своей задаче (app.c).
#ifndef PC_NAT_H
#define PC_NAT_H
#include <stdint.h>

#define PC_NAT_TCP     5                // соединений TCP сразу: столько сокетов прошивка даёт приложению
#define PC_NAT_UDP     8                // портов UDP сразу
#define PC_NAT_PING    4                // ответов на ping ждём сразу
#define PC_NAT_NAMES   4                // вопросов DNS сразу
#define PC_NAT_OUT     16384            // на соединение: байты из сети, ещё не подтверждённые ПК
#define PC_NAT_IN      8192             // и байты от ПК, ещё не ушедшие в сеть
#define PC_NAT_MTU     1500             // самый длинный пакет IP в кадре Ethernet
#define PC_NAT_FRAME   1514

// Адреса IPv4 здесь — обычные числа: 10.0.2.15 = 0x0A00020F.
typedef struct pc_nat_host {
    void *ctx;
    uint32_t (*millis)(void *ctx);
    int  (*room)(void *ctx);                                                // сколько кадров ещё примет очередь к карте
    void (*frame)(void *ctx, const uint8_t *data, int len);                 // кадр — в эту очередь
    // TCP. open начинает соединение и сразу возвращает его номер (−1 — свободных нет); ready: 0 — ещё идёт,
    // 1 — есть, −1 — не вышло. send — сколько байт принято (0 — занято, позже), recv: 0 — пока ничего; −1 у обоих —
    // соединения больше нет.
    int  (*tcp_open)(void *ctx, uint32_t ip, uint16_t port);
    int  (*tcp_ready)(void *ctx, int h);
    int  (*tcp_send)(void *ctx, int h, const uint8_t *data, int len);
    int  (*tcp_recv)(void *ctx, int h, uint8_t *data, int cap);
    void (*tcp_close)(void *ctx, int h);
    // UDP. recv: длина датаграммы (может быть 0) или −1 — ничего нет.
    int  (*udp_open)(void *ctx);
    void (*udp_send)(void *ctx, int h, uint32_t ip, uint16_t port, const uint8_t *data, int len);
    int  (*udp_recv)(void *ctx, int h, uint32_t *ip, uint16_t *port, uint8_t *data, int cap);
    void (*udp_close)(void *ctx, int h);
    // ping: id и seq — номера в запросе, ответ приходит с ними же. recv: длина данных или −1.
    void (*ping_send)(void *ctx, uint32_t ip, uint16_t id, uint16_t seq, const uint8_t *data, int len);
    int  (*ping_recv)(void *ctx, uint32_t *ip, uint16_t *id, uint16_t *seq, uint8_t *data, int cap);
    // DNS: start — начать поиск имени в месте slot (0…PC_NAT_NAMES−1), ready: 0 — ещё ищем, 1 — адрес есть, −1 — нет.
    void (*name_start)(void *ctx, int slot, const char *name);
    int  (*name_ready)(void *ctx, int slot, uint32_t *ip);
} pc_nat_host_t;

typedef struct pc_nat_tcp {
    uint8_t  state;                     // см. pc_nat.c
    uint8_t  guest_fin, net_eof;        // ПК закрыл свою сторону; сеть закрыла свою
    uint8_t  fin_sent, ack_due, tries;
    int      sock;
    uint32_t ip;  uint16_t port, gport; // адрес сервера, порт сервера, порт ПК
    uint32_t rcv_nxt;                   // какой байт от ПК ждём следующим
    uint32_t snd_una, snd_nxt;          // первый неподтверждённый байт к ПК и тот, что посылаем следующим
    uint32_t snd_max;                   // первый ещё ни разу не посланный: после повтора snd_nxt отходит назад, а он — нет
    uint32_t snd_wnd;                   // сколько ПК готов принять
    uint16_t mss, wnd_told;             // длина сегмента, которую принимает ПК; окно, которое мы ему объявили
    uint32_t timer, rto, seen;          // когда послали последнее; срок повтора; когда был обмен
    uint32_t talk;                      // когда в последний раз шли сами данные, а не только подтверждения
    uint32_t out_at, out_len;           // кольцо байт к ПК: начало — байт snd_una
    uint32_t in_at, in_len;             // кольцо байт в сеть
    uint8_t *out, *in;
} pc_nat_tcp_t;
typedef struct { uint8_t used; int sock; uint16_t gport; uint32_t seen; } pc_nat_udp_t;
typedef struct { uint8_t used; uint32_t ip; uint16_t id, seq; uint32_t at; } pc_nat_ping_t;
typedef struct { uint8_t used; uint16_t gport, port; uint32_t server; int qlen; uint8_t query[300]; } pc_nat_name_t;

typedef struct pc_nat {
    pc_nat_host_t h;
    uint8_t  guest_mac[6];
    uint32_t guest_ip;                  // чей адрес видели у ПК последним
    uint16_t ip_id;
    uint32_t isn;                       // откуда берём начальные номера байт
    pc_nat_tcp_t  tcp[PC_NAT_TCP];
    pc_nat_udp_t  udp[PC_NAT_UDP];
    pc_nat_ping_t ping[PC_NAT_PING];
    pc_nat_name_t name[PC_NAT_NAMES];
    uint8_t  pkt[PC_NAT_FRAME + 2];     // кадр, который собираем
    uint8_t  tmp[2048];
    uint32_t bad, resent, refused;      // испорченные пакеты от ПК, повторы к нему, отказы в соединении
} pc_nat_t;

// Память под кольца соединений: PC_NAT_TCP * (PC_NAT_OUT + PC_NAT_IN) байт.
void pc_nat_init(pc_nat_t *n, const pc_nat_host_t *h, uint8_t *memory);
// Кадр, который отправила карта ПК.
void pc_nat_guest(pc_nat_t *n, const uint8_t *frame, int len);
// Обслужить соединения. Возвращает, сколько сделано: 0 — можно поспать.
int  pc_nat_poll(pc_nat_t *n);
// Закрыть всё (ПК перезапущен или слой уходит).
void pc_nat_reset(pc_nat_t *n);
// Есть ли открытые соединения и ожидания (нет — опрашивать сеть незачем).
int  pc_nat_active(const pc_nat_t *n);
extern const uint8_t pc_nat_mac[6];     // адрес Ethernet «маршрутизатора»
#endif
