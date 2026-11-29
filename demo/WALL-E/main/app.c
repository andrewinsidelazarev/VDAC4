/* ROOMTEST (папка WALL-E, на экране — LAST SHIFT) — приложение ESP32-S3 для платы VDAC4.
 *
 * Кто что делает. Комнату и робота рисует 3D-сопроцессор BL616 — он вместе с ядром Tang изображает
 * видеочип FT812. ESP32-S3 здесь «ведущий»: считает движение робота (src/scene.c), для каждого кадра
 * собирает список команд и кладёт его в кольцо команд FT812. Z80 только запускает приложение и
 * передаёт клавиши (launcher/). Сначала стоит прочитать README.md, потом этот файл, потом src/scene.c.
 *
 * Кольцо команд. RAM_CMD — кольцевой буфер на 4096 байт в памяти FT812. ESP пишет команды по своему
 * указателю записи wp и сообщает его в регистр REG_CMD_WRITE; сопроцессор выполняет команды и двигает
 * указатель чтения REG_CMD_READ (rp). Оба указателя — смещения в байтах от начала кольца, 0…4092.
 * Свободно в кольце (rp - wp - 4) байт по модулю 4096: одно слово всегда остаётся пустым, иначе полное
 * и пустое кольцо выглядели бы одинаково (rp == wp). rp == 4095 — сопроцессор встал с ошибкой.
 *
 * Конвейер кадров (28.11.2026). Раньше ESP после каждого кадра ждала, пока сопроцессор выполнит его
 * целиком (rp == wp), и только потом считала и отправляла следующий. Пока ESP считала, BL616 стоял без
 * дела, а пока BL616 рисовал (~20 мс), ESP ждала. Теперь ESP отправляет кадр N и ждёт конца не его, а
 * прошлого кадра N-1. Пока ESP ждёт и считает кадр N+1, BL616 уже рисует кадр N — он стоит, только если
 * ESP не успевает. Порядок команд для сопроцессора прежний, поэтому три цели рисования (см. task) по-
 * прежнему не дают рисовать в показываемую или ждущую показа картинку.
 */
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "zm_app.h"
#include "scene.h"
#include "vdac3d.h"

/* Адреса FT812 (FT81x Programmers Guide): кольцо команд, его указатели и сброс сопроцессора. */
#define RAM_CMD 0x308000u
#define REG_READ 0x3020f8u      /* REG_CMD_READ: докуда сопроцессор выполнил кольцо */
#define REG_WRITE 0x3020fcu     /* REG_CMD_WRITE: докуда ESP записала кольцо */
#define REG_RESET 0x302020u     /* REG_CPURESET: 1 — держать сопроцессор в сбросе */
/* Команды сопроцессора, нужные этому файлу (команды 3D — в src/scene.c и vdac3d.h). */
#define CMD_DLSTART 0xffffff00u
#define CMD_SWAP 0xffffff01u
#define CMD_TEXT 0xffffff0cu
#define CMD_SETBITMAP 0xffffff43u
/* Где в RAM_G лежат текстура комнаты и её палитра (их заливает room_assets). */
#define TEXTURE 0x180000u
#define PALETTE 0x184000u

static const zm_core_t *core;   /* таблица функций прошивки ESP (zm_app.h) */
static zm_app_t app;            /* описание приложения для прошивки */
static room_state state;        /* положение робота, камеры и режимы */
static volatile int running,finished;   /* running = 0 — просьба остановиться; finished — задача вышла */
static void *input_lock;        /* замок клавиш: их пишет обработчик команды Z80, читает задача кадров */
static uint16_t held_keys,pressed_keys;
static uint32_t input_time,wp;  /* wp — указатель записи кольца команд, байты */
static uint32_t words[ROOM_COMMAND_WORDS];   /* сюда собирается список команд кадра */
static unsigned fps100,bl100,triangles,peak_triangles;   /* что показывает HUD */
static uint32_t report_at,report_frames,report_bl;       /* окно замера скорости */

/* Записать n слов в кольцо команд. Слова идут кусками: не больше, чем свободно в кольце, и не через
 * его конец (кусок, упёршийся в конец, — отдельно, следующий начинается с 0). После каждого куска ESP
 * сдвигает REG_CMD_WRITE — сопроцессор сразу может его выполнять. Места нет 5 с — ошибка. */
static int fifo(const uint32_t *p,unsigned n){
    uint32_t t0=core->millis();
    while(n){
        uint32_t rp;
        if(!running||core->ft_read(REG_READ,&rp)!=ZM_OK||rp==4095)return 1;
        unsigned space=((rp-wp-4)&4095)/4;   /* свободных слов: одно слово всегда пустое */
        if(!space){if(core->millis()-t0>5000)return 1;core->delay(1);continue;}
        unsigned k=(4096-wp)/4;if(k>space)k=space;if(k>n)k=n;   /* до конца кольца, сколько свободно */
        if(core->ft_write(RAM_CMD+wp,p,k)!=ZM_OK)return 1;
        wp=(wp+4*k)&4095;
        if(core->ft_write(REG_WRITE,&wp,1)!=ZM_OK)return 1;
        p+=k;n-=k;t0=core->millis();
    }
    return 0;
}

/* Дождаться, пока сопроцессор выполнит кольцо до позиции end (смещение в кольце, байты). Не
 * выполнено ещё (wp - rp) байт, а записано после end — (wp - end) байт: если первое не больше второго,
 * указатель чтения уже прошёл end. Оба числа берутся по модулю 4096, поэтому переход через конец
 * кольца не мешает. Пример: end = 4000, ESP дописала ещё 600 байт (wp = 504), rp = 100 — не выполнено
 * 404 байта ≤ 600, значит, всё до 4000 выполнено. 1 — ошибка, срок 5 с или просьба остановиться. */
static int wait_until(uint32_t end){
    uint32_t t0=core->millis(),rp;
    while(running){
        if(core->ft_read(REG_READ,&rp)!=ZM_OK||rp==4095)return 1;
        if(((wp-rp)&4095)<=((wp-end)&4095))return 0;
        if(core->millis()-t0>5000)return 1;
        core->delay(1);
    }
    return 1;
}
/* Дождаться, пока сопроцессор выполнит всё записанное. */
static int finish(void){return wait_until(wp);}

/* Запись слов в память FT812 по адресу a — для room_assets, который заливает сетки и текстуру. */
static int upload(void *ctx,uint32_t a,const uint32_t *p,uint32_t n){(void)ctx;return core->ft_write(a,p,n)!=ZM_OK;}

/* Сброс сопроцессора: держать в сбросе, обнулить оба указателя кольца, отпустить. */
static int reset_copro(void){
    uint32_t one=1,zero=0;wp=0;
    return core->ft_write(REG_RESET,&one,1)!=ZM_OK||core->ft_write(REG_READ,&zero,1)!=ZM_OK||
        core->ft_write(REG_WRITE,&zero,1)!=ZM_OK||core->ft_write(REG_RESET,&zero,1)!=ZM_OK;
}

/* Добавить в список CMD_TEXT: строку text шрифтом 26 в точке x, y. Строка с нулём в конце
 * дополняется нулями до целого слова. */
static int append_text(unsigned *n,unsigned x,unsigned y,const char *text){
    unsigned bytes=(unsigned)strlen(text)+1,sz=(bytes+3)/4;
    if(*n+3+sz>ROOM_COMMAND_WORDS)return 1;
    words[(*n)++]=CMD_TEXT;words[(*n)++]=x|(y<<16);words[(*n)++]=26;
    memset(words+*n,0,sz*4);memcpy(words+*n,text,bytes);*n+=sz;return 0;
}

/* Показать кадр: список отображения FT812 — картинка из цели target, растянутая на экран, поверх неё
 * HUD (строки текста), затем CMD_SWAP — сменить показываемый список на этот. */
static int present(uint32_t target){
    unsigned n=0,w,h;room_size(&state,&w,&h);
    unsigned vw=(state.resolution==1)?960:768,vh=(state.resolution==1)?540:576;   /* размер на экране */
    unsigned x=(1024-vw)/2,y=112+(576-vh)/2;
#define W(v) words[n++]=(uint32_t)(v)
    W(CMD_DLSTART);W(0x02080f18u);W(0x26000007u);W(0x04ffffffu);W(0x27000004u);   /* фон, очистка, цвет */
    W(0x22000000u); /* SAVE_CONTEXT */
    W(CMD_SETBITMAP);W(target);W(7u|(w<<16));W(h);   /* картинка RGB565 w × h из цели */
    W(0x29000000u|((vw>>9)<<2)|(vh>>9));W(0x08000000u|((vw&511)<<9)|(vh&511));   /* размер на экране */
    W(0x15000000u|((w*256+vw/2)/vw));W(0x19000000u|((h*256+vh/2)/vh));   /* масштаб: растянуть */
    W(0x1f000001u);W(0x40000000u|(x*16<<15)|(y*16));W(0x21000000u);W(0x23000000u);   /* нарисовать */
    char line[128];
    snprintf(line,sizeof line,"LAST SHIFT / VDAC4 ROOM TEST   %ux%u RGB565   SSAA %s",w,h,state.ssaa?"ON":"OFF");
    if(append_text(&n,32,18,line))return 1;
    snprintf(line,sizeof line,"FPS %u.%02u   BL616 %u.%02u ms   TRI %u (peak %u)",fps100/100,fps100%100,bl100/100,bl100%100,triangles,peak_triangles);
    if(append_text(&n,32,49,line))return 1;
    snprintf(line,sizeof line,"LAMP %s   ROBOT LIGHT %s   %s   %s",state.lamp?"ON":"OFF",state.light?"ON":"OFF",state.pause?"PAUSED":state.automatic?"AUTO PATH":"MANUAL",state.orbit?"CAMERA MOVING":"FIXED CAMERA");
    if(append_text(&n,32,80,line))return 1;
    if(append_text(&n,32,704,"WASD move  SPACE lamp  L light  P pause  E camera  B auto  R reset"))return 1;
    if(append_text(&n,32,735,"1:256x192  2:320x180  3:320x240  F:SSAA  CAPS+SPACE: stop"))return 1;
    W(0);W(CMD_SWAP);   /* DISPLAY, затем смена списка */
#undef W
    return fifo(words,n);
}

/* Клавиши для кадра: зажатые сейчас и нажатые с прошлого кадра. Z80 шлёт их не реже чем раз в
 * 500 мс; дольше тишина — Z80 пропала, клавиш нет. */
static uint16_t read_input(void){
    core->mutex_lock(input_lock);
    uint16_t keys=held_keys|pressed_keys;pressed_keys=0;
    if(core->millis()-input_time>500)keys=0;
    core->mutex_unlock(input_lock);return keys;
}
/* Замер фаз BL616 (версия 0.3, 28.11.2026). Сопроцессор BL616 ведёт суммы времени по фазам своей
 * работы и после каждого CMD_3D_RENDER кладёт их в RAM_G по адресу DIAG_ADDR — если программа
 * попросила, записав туда метку DIAG_RESET (task делает это при запуске). Слова блока (все — суммы с
 * метки, кроме последнего): 0 — метка DIAG_RUN; 1 — число RENDER; 2…7 — мкс RENDER: всего, подготовка,
 * очистка полос, растеризация, ожидание передачи полосы, хвост; 8 — мкс простоя шины, когда в очереди
 * ПЛИС нет места; 9 — мкс чтения из ПЛИС (за всё время, не только в RENDER); 10, 11 — мкс и число
 * CMD_3D_TEXMESH; 12 — треугольники; 13 — кусков чтения; 14 — опросов готовности чтения; 15 — частота
 * слов чтения, Гц. Раз в окно замера приложение читает 16 слов и пишет в журнал разницу с прошлым
 * разом на один RENDER: так видно, куда уходит кадр вне «BL616 … ms» на экране (там только RENDER). */
#define DIAG_ADDR 0x1dfe00u
#define DIAG_RESET 0x3d1a6000u
#define DIAG_RUN 0x3d1a6001u
#define DIAG_WORDS 16u
static uint32_t diag_prev[DIAG_WORDS];
static int diag_have;   /* diag_prev прочитан */
static void report_bl616(void){
    uint32_t d[DIAG_WORDS];
    for(unsigned i=0;i<DIAG_WORDS;i++)if(core->ft_read(DIAG_ADDR+4*i,&d[i])!=ZM_OK)return;
    if(d[0]!=DIAG_RUN){diag_have=0;return;}   /* замер не идёт (метку стёрли) */
    const uint32_t n=d[1]-diag_prev[1];
    if(diag_have&&n){
        /* мкс на один RENDER; uint32 вычитаются по модулю — переход сумм через 2^32 не мешает */
#define PER(i) (unsigned)((d[i]-diag_prev[i])/n)
        core->log("ROOMTEST bl616 us/frame render %u texmesh %u x%u read %u room %u",PER(2),PER(10),
                  (unsigned)((d[11]-diag_prev[11])/n),PER(9),PER(8));
        core->log("ROOMTEST bl616 us/frame prep %u clear %u raster %u wait %u tail %u chunks %u polls %u",PER(3),PER(4),
                  PER(5),PER(6),PER(7),PER(13),PER(14));
#undef PER
    }
    memcpy(diag_prev,d,sizeof d);diag_have=1;
}

/* Номер режима: сменился — окно замера скорости начинается заново. */
static unsigned config_id(void){return state.resolution|(state.ssaa<<2)|(state.lamp<<3)|(state.light<<4)|(state.orbit<<5)|(state.pause<<6)|(state.automatic<<7);}
static void reset_stats(uint32_t now){report_at=now;report_frames=report_bl=0;fps100=bl100=peak_triangles=0;}

/* Задача кадров: подготовка сопроцессора и сцены, потом кадр за кадром до просьбы остановиться. */
static void task(void *unused){
    (void)unused;int opened=0;
    if(core->size<offsetof(zm_core_t,ft_close)+sizeof(core->ft_close)||!core->ft_open||!core->ft_read||!core->ft_write||!core->ft_close){core->log("roomtest: FT host ABI 1.3 required");goto done;}
    opened=1;
    if(core->ft_open(15000)!=ZM_OK){core->log("roomtest: cannot open FT812");goto done;}
    if(reset_copro())goto error;
    /* CMD_3D_INFO пишет ответ в следующие за ним два слова кольца: версия 3D API и, после
     * CMD_3D_RENDER, число треугольников кадра и время отрисовки BL616 в мс. */
    uint32_t query[3]={CMD_3D_INFO,0,0},info;
    if(fifo(query,3)||finish()||core->ft_read(RAM_CMD+4,&info)!=ZM_OK)goto error;
    if((info>>24)!=0x3d||((info>>16)&255)<3){core->log("roomtest: VDAC4 3D API v3 required");goto done;}
    /* 3D API 4 (прошивка BL616 42): сетки комнаты — «не меняются», BL616 читает их по шине один раз
     * (замер 28.11.2026: чтение сеток — 3,4 мс кадра). Версия 3 на этот флаг отвечает ошибкой. */
    const unsigned api=(info>>16)&255;
    room_static_meshes(api>=4);
    room_geometry_info geo;
    if(room_assets(upload,0,&geo)){core->log("roomtest: scene upload failed");goto done;}
    uint32_t tex[]={CMD_3D_TEXTURE,TEXTURE,128u|(128u<<16),VDAC3D_INDEX8_MATERIAL,PALETTE};
    if(fifo(tex,5)||finish())goto error;
    /* Замер фаз BL616 (report_bl616): метка DIAG_RESET обнуляет суммы, ноль в слове режима
     * (DIAG_ADDR + 0xC0) выключает перебор вариантов работы с памятью, который могли оставить
     * старые программы замеров. */
    uint32_t zero=0,reset=DIAG_RESET;
    if(core->ft_write(DIAG_ADDR+0xc0u,&zero,1)!=ZM_OK||core->ft_write(DIAG_ADDR,&reset,1)!=ZM_OK)goto error;
    diag_have=0;
    core->log("roomtest: API %u limit %u; %u vertices %u input triangles %u room batches",(info>>16)&255,info&65535,geo.vertices,geo.triangles,geo.batches);
    core->log("roomtest: %u bytes uploaded; triple buffers; frame pipeline; static room meshes %s",
              geo.asset_bytes,api>=4?"on":"off (3D API < 4)");
    uint32_t previous=core->millis(),frame=0;reset_stats(previous);
    unsigned cfg=config_id(),warmup=3;
    /* Конвейер: кадр, отправленный прошлым проходом, — «в работе». Помним, где в кольце он кончается
     * (queued_end) и где лежит его ответ CMD_3D_INFO (queued_result). */
    int queued=0;
    uint32_t queued_end=0,queued_result=0;
    while(running){
        uint32_t now=core->millis();
        room_step(&state,read_input(),(now-previous)*.001f);previous=now;
        unsigned next_cfg=config_id();
        if(next_cfg!=cfg){cfg=next_cfg;warmup=3;reset_stats(now);}
        /* Три цели в RAM_G по очереди: кадр N рисуется в цель N % 3. Показан кадр N-2 или уже N-1,
         * ждёт показа самое позднее N-1 — их цели этот кадр не трогает. */
        uint32_t target=(frame%3)*ROOM_TARGET_STRIDE;
        unsigned n=room_frame(words,ROOM_COMMAND_WORDS,&state,target);
        if(!n||fifo(words,n))goto error;
        /* Запрос статистики — сразу после CMD_3D_RENDER, ответ ляжет во второе слово запроса. */
        uint32_t result=(wp+8)&4095,stats=0;
        if(fifo(query,3)||present(target))goto error;
        uint32_t end=wp;
        frame++;
        if(!queued){   /* первый кадр: ждать пока нечего, сразу считать следующий */
            queued=1;queued_end=end;queued_result=result;core->delay(1);continue;
        }
        /* Ждём прошлый кадр, а не этот: этот BL616 рисует, пока мы ждём и считаем следующий. Ответ
         * прошлого кадра цел: после него в кольце лишь этот кадр (~0,6 КБ из 4), и затереть его ESP
         * не может — пишет только в место, которое сопроцессор уже прошёл. */
        if(wait_until(queued_end)){if(!running)break;goto error;}
        if(core->ft_read(RAM_CMD+queued_result,&stats)!=ZM_OK)goto error;
        queued_end=end;queued_result=result;
        triangles=stats&65535;if(triangles>peak_triangles)peak_triangles=triangles;
        core->delay(1); /* уступить процессор прошивке; входит в FPS */
        now=core->millis();
        if(warmup){warmup--;reset_stats(now);continue;}   /* первые 3 кадра режима — не в счёт */
        report_frames++;report_bl+=stats>>16;
        uint32_t elapsed=now-report_at;
        if(elapsed>=2000){
            fps100=(unsigned)((uint64_t)report_frames*100000u/elapsed);
            bl100=(unsigned)((uint64_t)report_bl*100u/report_frames);
            unsigned w,h;room_size(&state,&w,&h);
            core->log("ROOMTEST frames=%u ms=%u fps100=%u bl100=%u tri=%u peak=%u res=%ux%u aa=%u lamp=%u light=%u",report_frames,elapsed,fps100,bl100,triangles,peak_triangles,w,h,state.ssaa,state.lamp,state.light);
            report_bl616();
            report_at=now;report_frames=report_bl=0;
        }
    }
    goto done;
error:
    core->log("roomtest: FT command failed / stopped (wp=%u)",wp);
done:
    running=0;if(opened)core->ft_close();finished=1;
}

/* Запуск приложения прошивкой: задача кадров — на ядре 1, приоритет 3, стек 8 КБ. */
static int start(const zm_core_t *c){
    core=c;running=1;finished=0;wp=0;held_keys=pressed_keys=0;input_time=0;
    room_reset(&state);input_lock=core->mutex_create();
    if(!input_lock){running=0;finished=1;return ZM_NO_MEMORY;}
    int rc=core->task_start(task,0,8192,3,1);
    if(rc!=ZM_OK){running=0;finished=1;}return rc;
}
/* Остановка: попросить задачу выйти и подождать её до 5 с. */
static void stop(void){running=0;for(unsigned i=0;i<1000&&!finished;i++)core->delay(5);}
/* Команда 0xE0 от Z80: три байта, первые два — битовая маска клавиш (ROOM_KEYS_*). */
static int command(uint8_t cmd,const uint8_t *p,uint16_t n){
    if(cmd!=0xe0)return ZM_ERROR;
    uint8_t ok=n==3&&running;
    if(ok){
        uint16_t keys=p[0]|((uint16_t)p[1]<<8);
        core->mutex_lock(input_lock);pressed_keys|=keys&~held_keys;held_keys=keys;input_time=core->millis();core->mutex_unlock(input_lock);
    }
    core->reply(0xf1,&ok,1);return ZM_OK;
}
/* Точка входа ELF: загрузчик прошивки зовёт её и получает описание приложения. */
int main(int argc,char **argv){
    if(argc<3)return 0;
    memset(&app,0,sizeof app);app.size=sizeof app;app.abi_major=ZM_APP_ABI_MAJOR;app.abi_minor=3;
    app.name="roomtest";app.version="0.4";app.command_first=app.command_last=0xe0;app.start=start;app.stop=stop;app.command=command;
    *(const zm_app_t**)argv[2]=&app;return ZM_APP_ABI_MAJOR;
}
