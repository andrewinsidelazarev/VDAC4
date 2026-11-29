#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ft_copro.h"
#include "scene.h"
#include "vdac3d.h"
static uint8_t memory[0x400000];
static ftc_t cop;
static uint32_t wp,words[ROOM_COMMAND_WORDS];
static unsigned maxtris;
static uint32_t get(uint32_t a){uint32_t v;memcpy(&v,memory+a,4);return v;}
static void put(uint32_t a,uint32_t v){memcpy(memory+a,&v,4);}
static void rd(void *ctx,uint32_t a,uint32_t *p,uint32_t n){(void)ctx;assert(a+4*n<=sizeof memory);memcpy(p,memory+a,4*n);}
static void wr(void *ctx,uint32_t a,const uint32_t *p,uint32_t n){(void)ctx;assert(a+4*n<=sizeof memory);memcpy(memory+a,p,4*n);}
static void status(void *ctx,ftc_status_t *s){(void)ctx;memset(s,0,sizeof *s);s->cmd_read=get(FTC_REG_CMD_READ);s->cmd_write=get(FTC_REG_CMD_WRITE);s->cmd_dl=get(FTC_REG_CMD_DL);}
static int upload(void *ctx,uint32_t a,const uint32_t *p,uint32_t n){wr(ctx,a,p,n);return 0;}
static void commands(const uint32_t *p,unsigned n){
    assert(n&&n<1024);
    for(unsigned i=0;i<n;i++){put(FTC_RAM_CMD+wp,p[i]);wp=(wp+4)&4095;}
    put(FTC_REG_CMD_WRITE,wp);
    for(int k=0;k<100000;k++){
        ftc_poll(&cop);
        if(cop.fault){fprintf(stderr,"COPRO FAULT %d cmd=%08x\n",cop.fault,cop.cmd);exit(2);}
        if(get(FTC_REG_CMD_READ)==wp)return;
    }
    fprintf(stderr,"FIFO timeout\n");exit(3);
}
static void render(room_state *s,unsigned frame){
    unsigned w,h;room_size(s,&w,&h);
    uint32_t target=(frame%3)*ROOM_TARGET_STRIDE;
    assert(target+w*h*2<=0x100000);
    unsigned n=room_frame(words,ROOM_COMMAND_WORDS,s,target);assert(n>0&&n<1024);commands(words,n);
    assert(!cop.g3d.dropped);assert(cop.g3d.ntris>100);
    if(cop.g3d.ntris>maxtris)maxtris=cop.g3d.ntris;
}
static void ppm(const char *path,room_state *s,uint32_t target){
    unsigned w,h;room_size(s,&w,&h);FILE *f=fopen(path,"wb");assert(f);fprintf(f,"P6\n%u %u\n255\n",w,h);
    for(unsigned i=0;i<w*h;i++){
        uint16_t p;memcpy(&p,memory+target+i*2,2);
        uint8_t rgb[3]={(uint8_t)((p>>11)*255/31),(uint8_t)(((p>>5)&63)*255/63),(uint8_t)((p&31)*255/31)};fwrite(rgb,1,3,f);
    }fclose(f);
}
int main(int argc,char **argv){
    ftc_bus_t bus={0};bus.rd=rd;bus.wr=wr;bus.status=status;ftc_init(&cop,&bus);
    room_geometry_info info;assert(!room_assets(upload,0,&info));
    uint32_t tex[]={CMD_3D_TEXTURE,0x180000u,128|(128<<16),VDAC3D_INDEX8_MATERIAL,0x184000u};commands(tex,5);
    room_state s;room_reset(&s);render(&s,0);ppm(argc>1?argv[1]:"room.ppm",&s,0);
    if(argc>2){s.lamp=0;render(&s,1);ppm(argv[2],&s,ROOM_TARGET_STRIDE);}
    unsigned frame=2;
    for(unsigned resolution=0;resolution<3;resolution++)for(unsigned aa=0;aa<2;aa++)for(unsigned lamp=0;lamp<2;lamp++)for(unsigned light=0;light<2;light++){
        room_reset(&s);s.resolution=(uint8_t)resolution;s.ssaa=(uint8_t)aa;s.lamp=(uint8_t)lamp;s.light=(uint8_t)light;
        render(&s,frame++);
    }
    for(unsigned i=0;i<100;i++){
        room_reset(&s);s.time=i*.7f;s.orbit=1;s.x=-5+(i%10);s.z=-4+(i/10)*.6f;s.yaw=i*.31f;
        render(&s,frame++);
    }
    room_reset(&s);room_step(&s,ROOM_KEYS_LAMP,.016f);assert(!s.lamp);
    room_step(&s,ROOM_KEYS_LAMP,.016f);assert(!s.lamp); /* holding does not retrigger */
    room_step(&s,0,.016f);room_step(&s,ROOM_KEYS_LAMP,.016f);assert(s.lamp);
    printf("PASS: %u rendered frames; %u source triangles; %u max visible; no dropped triangles\n",frame,info.triangles,maxtris);
    printf("assets=%u bytes, room batches=%u; PC render validates output, NOT hardware FPS\n",info.asset_bytes,info.batches);
    return 0;
}
