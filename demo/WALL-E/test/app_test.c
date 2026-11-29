/* Проверка транспорта приложения на ПК: настоящий main/app.c работает с настоящим сопроцессором BL616
 * (vendor/copro, тот же код, что в прошивке BL616), память FT812 — массив memory. Часы — модельные:
 * millis прибавляет 5 мс за вызов, delay — сколько попросили; это не скорость платы.
 *
 * Сопроцессор выполняет кольцо команд, только когда приложение читает REG_CMD_READ (board_read), —
 * так проверяются переход кольца через конец и время жизни ответов CMD_3D_INFO.
 *
 * Режимы (второй аргумент):
 *   без него — сопроцессор выполняет всё записанное при каждом чтении REG_CMD_READ;
 *   lazy     — только при каждом пятом чтении: кадры копятся в кольце (до ожидания приложение
 *              читает REG_CMD_READ три раза за кадр, поэтому каждое третье чтение выполняло бы прошлый
 *              кадр всегда вовремя). Так проверяется конвейер
 *              кадров (28.11.2026): в кольце бывает два кадра сразу (ESP отправила следующий, не
 *              дождавшись прошлого), но не больше двух, а статистика кадра читается правильная. */
#define main room_app_entry
#include "../main/app.c"
#undef main
#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include "ft_copro.h"
static uint8_t memory[0x400000];
static ftc_t cop;
static uint32_t ticks,swaps,reset_count;
static unsigned faults,reports;
static int lazy;                  /* режим lazy */
static unsigned polls;            /* чтений REG_CMD_READ */
static unsigned max_queued_swaps; /* больше всего кадров (команд CMD_SWAP) сразу ждало в кольце */
static uint32_t get(uint32_t a){uint32_t v;memcpy(&v,memory+a,4);return v;}
static void put(uint32_t a,uint32_t v){memcpy(memory+a,&v,4);}
static void bus_read(void *ctx,uint32_t a,uint32_t *p,uint32_t n){(void)ctx;assert(a+n*4<=sizeof memory);memcpy(p,memory+a,n*4);}
static void bus_write(void *ctx,uint32_t a,const uint32_t *p,uint32_t n){
    (void)ctx;assert(a+n*4<=sizeof memory);memcpy(memory+a,p,n*4);
    if(a==FTC_REG_DLSWAP&&p[0]){swaps++;put(a,0);}   /* смена списка отображения — кадр показан */
}
static void bus_status(void *ctx,ftc_status_t *s){
    (void)ctx;memset(s,0,sizeof *s);s->cmd_read=get(FTC_REG_CMD_READ);s->cmd_write=get(FTC_REG_CMD_WRITE);
    s->cmd_dl=get(FTC_REG_CMD_DL);s->cpureset=get(FTC_REG_CPURESET);s->resets=reset_count;
}
/* Сколько команд CMD_SWAP ждут в кольце: от указателя чтения до указателя записи. */
static unsigned queued_swaps(void){
    unsigned count=0;
    for(uint32_t at=get(FTC_REG_CMD_READ)&4095;at!=(get(FTC_REG_CMD_WRITE)&4095);at=(at+4)&4095)
        count+=get(RAM_CMD+at)==CMD_SWAP;
    return count;
}
static int board_write(uint32_t a,const uint32_t *p,uint32_t n){
    if(a==FTC_REG_CPURESET&&!p[0]&&get(a))reset_count++;
    memcpy(memory+a,p,n*4);return ZM_OK;
}
static int board_read(uint32_t a,uint32_t *v){
    /* Сопроцессор работает только здесь: при чтении REG_CMD_READ (в lazy — при каждом пятом). */
    if(a==FTC_REG_CMD_READ){
        unsigned queued=queued_swaps();if(queued>max_queued_swaps)max_queued_swaps=queued;
        if(!lazy||++polls%5==0){ftc_poll(&cop);assert(!cop.fault);}
    }
    *v=get(a);return ZM_OK;
}
static uint32_t board_ms(void){ticks+=5;return ticks;}
static void board_delay(uint32_t ms){ticks+=ms;if(swaps>=80)running=0;}   /* 80 кадров — хватит */
static int board_open(uint32_t timeout){(void)timeout;return ZM_OK;}
static void nothing(void){}
static void mutex_nothing(void *m){(void)m;}
static void logger(const char *fmt,...){
    va_list args;va_start(args,fmt);vprintf(fmt,args);va_end(args);putchar('\n');
    if(strstr(fmt,"failed")||strstr(fmt,"required"))faults++;
    if(!strncmp(fmt,"ROOMTEST ",9))reports++;
}
int main(int argc,char **argv){
    setvbuf(stdout,NULL,_IONBF,0);
    assert(argc==2||argc==3);lazy=argc==3&&!strcmp(argv[2],"lazy");
    FILE *f=fopen(argv[1],"rb");assert(f);   /* ПЗУ шрифтов FT812 — для текста HUD */
    assert(fread(memory+0x1e0000,1,0x120000,f)==0x120000);fclose(f);
    ftc_bus_t bus={0};bus.rd=bus_read;bus.wr=bus_write;bus.status=bus_status;ftc_init(&cop,&bus);
    zm_core_t board={0};board.size=sizeof board;board.ft_open=board_open;board.ft_close=nothing;
    board.ft_read=board_read;board.ft_write=board_write;board.millis=board_ms;board.delay=board_delay;
    board.log=logger;board.mutex_lock=board.mutex_unlock=mutex_nothing;
    core=&board;running=1;finished=0;room_reset(&state);task(0);
    printf("mode=%s finished=%d swaps=%u faults=%u reports=%u ticks=%u queued_frames_max=%u tri=%u peak=%u\n",
           lazy?"lazy":"eager",finished,swaps,faults,reports,ticks,max_queued_swaps,triangles,peak_triangles);
    /* Один опрос может выполнить сразу два кадра — тогда кадров 81. */
    assert(finished&&swaps>=80&&swaps<=81&&!faults&&reports>0);
    assert(get(FTC_REG_CMD_DL)>100&&get(FTC_REG_CMD_DL)<8192);
    assert(cop.g3d.dropped==0);
    /* Статистика прочитана из ответа своего кадра: в сцене 466 треугольников, после отсечения меньше,
     * но не ноль (чужое слово кольца дало бы мусор или 0). */
    assert(triangles>0&&peak_triangles>0&&peak_triangles<=466);
    /* Конвейер: в кольце не больше двух кадров; в lazy — бывает ровно два. */
    assert(max_queued_swaps<=2);
    if(lazy)assert(max_queued_swaps==2);
    printf("PASS: app ran %u complete display lists (%s copro), FIFO wrapped, ROM-font HUD, frame reports=%u, "
           "up to %u frames queued; simulated clock only\n",swaps,lazy?"lazy":"eager",reports,max_queued_swaps);
    return 0;
}
