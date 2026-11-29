/* Original maintenance-room benchmark. No film/game character assets. */
#include "scene.h"
#include "vdac3d.h"
#include <math.h>
#include <string.h>

#define PI 3.14159265358979323846f
#define BATCHES 4
#define VERTS 480
#define FACES 240
#define RV_ON  0x100000u
#define RV_OFF 0x110000u
#define RF     0x120000u
#define ROBOT_V 0x160000u
#define ROBOT_F 0x162000u
#define EMIT_V  0x164000u
#define EMIT_F  0x166000u
#define TEX     0x180000u
#define PAL     0x184000u
#define VSTRIDE 8192u
#define FSTRIDE 2048u
typedef struct {float x,y,z;} vec;
typedef struct {
    vdac3d_vertex on[VERTS],off[VERTS];
    vdac3d_face faces[FACES];
    unsigned nv,nf;
} batch;
static batch room[BATCHES];
static unsigned nb;
static vdac3d_flat_vertex robot_v[512],emit_v[64];
static vdac3d_flat_face robot_f[1024],emit_f[96];
static unsigned rnv,rnf,env,enf;
static uint32_t texture_words[4096],palette[512];
static int overflow;

static vec sub(vec a,vec b){return (vec){a.x-b.x,a.y-b.y,a.z-b.z};}
static vec cross(vec a,vec b){return (vec){a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static float dot(vec a,vec b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static vec unit(vec a){float n=sqrtf(dot(a,a));return n>0?(vec){a.x/n,a.y/n,a.z/n}:(vec){0,1,0};}
static uint16_t rgb565(unsigned r,unsigned g,unsigned b){return (uint16_t)(((r>>3)<<11)|((g>>2)<<5)|(b>>3));}
static uint32_t fixed(float x){return (uint32_t)(int32_t)lroundf(x*65536.0f);}
static uint32_t angle(float turns){return (uint32_t)(int32_t)lroundf(turns*65536.0f)&65535u;}

/* Room lighting is authored once at vertices. Robot uses BL616's native LIGHT. */
static void vertex_light(vdac3d_vertex *v,vec p,vec normal,int lit){
    vec d=sub((vec){3.7f,5.3f,4.5f},p);
    float dist2=dot(d,d), facing=dot(normal,unit(d));
    if(facing<0)facing=0;
    float lamp=lit?2.6f*facing/(1.0f+dist2*.10f):0;
    v->r=(uint16_t)((.35f+lamp)*4096);
    v->g=(uint16_t)((.48f+lamp*.65f)*4096);
    v->b=(uint16_t)((.58f+lamp*.28f)*4096);
}
static void quad(vec a,vec b,vec c,vec d,vec normal,unsigned tile){
    if(nb>=BATCHES){overflow=1;return;}
    batch *m=&room[nb];
    if(m->nv+4>VERTS||m->nf+2>FACES){if(++nb>=BATCHES){overflow=1;return;}m=&room[nb];}
    vec p[4]={a,b,c,d};
    const unsigned tx=(tile%4)*32,ty=(tile/4)*32;
    const uint16_t uv[4][2]={{0,0},{31*16,0},{31*16,31*16},{0,31*16}};
    unsigned first=m->nv;
    for(unsigned i=0;i<4;i++){
        vdac3d_vertex v={(int16_t)lroundf(p[i].x*256),(int16_t)lroundf(p[i].y*256),(int16_t)lroundf(p[i].z*256),
            (uint16_t)(tx*16+uv[i][0]),(uint16_t)(ty*16+uv[i][1]),4096,4096,4096};
        vertex_light(&v,p[i],normal,1);m->on[m->nv]=v;
        vertex_light(&v,p[i],normal,0);m->off[m->nv++]=v;
    }
    int reverse=dot(cross(sub(c,a),sub(b,a)),normal)<0;
    m->faces[m->nf++]=(vdac3d_face){(uint16_t)first,(uint16_t)(first+(reverse?2:1)),(uint16_t)(first+(reverse?1:2)),0};
    m->faces[m->nf++]=(vdac3d_face){(uint16_t)first,(uint16_t)(first+(reverse?3:2)),(uint16_t)(first+(reverse?2:3)),0};
}
static void box(float x,float y,float z,float sx,float sy,float sz,unsigned tile){
    vec p[8];for(int i=0;i<8;i++)p[i]=(vec){x+((i&1)?sx:-sx)*.5f,y+((i&2)?sy:-sy)*.5f,z+((i&4)?sz:-sz)*.5f};
    static const unsigned q[6][4]={{0,1,3,2},{4,5,7,6},{0,1,5,4},{2,3,7,6},{0,2,6,4},{1,3,7,5}};
    static const vec n[6]={{0,0,-1},{0,0,1},{0,-1,0},{0,1,0},{-1,0,0},{1,0,0}};
    for(int k=0;k<6;k++)quad(p[q[k][0]],p[q[k][1]],p[q[k][2]],p[q[k][3]],n[k],tile);
}
static void flat_box(float x,float y,float z,float sx,float sy,float sz,uint16_t color,int emitter){
    vdac3d_flat_vertex *vs=emitter?emit_v:robot_v;
    vdac3d_flat_face *fs=emitter?emit_f:robot_f;
    unsigned *nv=emitter?&env:&rnv,*nf=emitter?&enf:&rnf;
    if(*nv+8>(emitter?64u:512u)||*nf+12>(emitter?96u:1024u)){overflow=1;return;}
    vec p[8];unsigned base=*nv;
    for(int i=0;i<8;i++){
        p[i]=(vec){x+((i&1)?sx:-sx)*.5f,y+((i&2)?sy:-sy)*.5f,z+((i&4)?sz:-sz)*.5f};
        vs[(*nv)++]=(vdac3d_flat_vertex){(int16_t)lroundf(p[i].x*128),(int16_t)lroundf(p[i].y*128),(int16_t)lroundf(p[i].z*128),0};
    }
    static const unsigned q[6][4]={{0,1,3,2},{4,5,7,6},{0,1,5,4},{2,3,7,6},{0,2,6,4},{1,3,7,5}};
    static const vec normal[6]={{0,0,-1},{0,0,1},{0,-1,0},{0,1,0},{-1,0,0},{1,0,0}};
    for(int k=0;k<6;k++){
        unsigned a=q[k][0],b=q[k][1],c=q[k][2],d=q[k][3];
        int rev=dot(cross(sub(p[c],p[a]),sub(p[b],p[a])),normal[k])<0;
        fs[(*nf)++]=(vdac3d_flat_face){(uint16_t)(base+a),(uint16_t)(base+(rev?c:b)),(uint16_t)(base+(rev?b:c)),color};
        fs[(*nf)++]=(vdac3d_flat_face){(uint16_t)(base+a),(uint16_t)(base+(rev?d:c)),(uint16_t)(base+(rev?c:d)),color};
    }
}
static void textures(void){
    uint8_t *pixels=(uint8_t*)texture_words;
    for(unsigned i=0;i<256;i++){
        unsigned r=i,g=i,b=i;
        if(i>=128&&i<192){r=70+(i-128)*2;g=42+(i-128);b=18+(i-128)/2;}
        palette[i*2]=0xff000000u|(r<<16)|(g<<8)|b;palette[i*2+1]=0;
    }
    palette[240*2]=0xff45e0c7u;palette[240*2+1]=VDAC3D_UNLIT;
    palette[241*2]=0xffefb344u;palette[241*2+1]=VDAC3D_UNLIT;
    palette[242*2]=0xff799eb4u;palette[242*2+1]=VDAC3D_UNLIT;
    for(unsigned y=0;y<128;y++)for(unsigned x=0;x<128;x++){
        unsigned tx=x%32,ty=y%32,tile=x/32+4*(y/32);
        unsigned noise=((x*17+y*29+(x^y)*3)%11),v=65+noise;
        switch(tile){
        case 0: v=(tx<2||ty<2)?20:95+noise; if(tx>27&&ty>27)v=35;break;
        case 1: v=(tx<2||ty<2)?19:76+noise; if(tx==4||ty==4)v=105;break;
        case 2: v=(tx<3||ty<3||tx>28||ty>28)?70:27; if(tx>7&&tx<25&&ty%6==0)v=108;break;
        case 3: v=((tx+ty)/7)%2?169:24;break;
        case 4: v=(tx<3||ty<3||tx>28||ty>28||tx==ty||tx+ty==31)?150:134+noise;break;
        case 5: v=9; if(tx>4&&tx<27&&ty>6&&ty<25&&(ty%5==0)&&(tx<20||ty==10))v=240;break;
        case 6: v=4; if((tx*37+ty*19)%113==0)v=242;break;
        case 7: v=(tx<2||tx>29)?162:48+noise; if(ty==10||ty==21)v=20;break;
        default:v=90+noise;break;
        }
        pixels[y*128+x]=(uint8_t)v;
    }
}
void room_reset(room_state *s){memset(s,0,sizeof *s);s->x=-1.5f;s->z=-1.5f;s->lamp=s->light=s->automatic=1;}
void room_size(const room_state *s,unsigned *w,unsigned *h){
    static const unsigned sizes[3][2]={{256,192},{320,180},{320,240}};
    *w=sizes[s->resolution%3][0];*h=sizes[s->resolution%3][1];
}
void room_step(room_state *s,uint16_t keys,float dt){
    uint16_t press=keys&~s->previous;
    if(press&ROOM_KEYS_RESET)room_reset(s);
    if(press&ROOM_KEYS_LAMP)s->lamp^=1;
    if(press&ROOM_KEYS_LIGHT)s->light^=1;
    if(press&ROOM_KEYS_PAUSE)s->pause^=1;
    if(press&ROOM_KEYS_ORBIT)s->orbit^=1;
    if(press&ROOM_KEYS_AA)s->ssaa^=1;
    if(press&ROOM_KEYS_RES1)s->resolution=0;
    if(press&ROOM_KEYS_RES2)s->resolution=1;
    if(press&ROOM_KEYS_RES3)s->resolution=2;
    if(press&ROOM_KEYS_BENCH)s->automatic^=1;
    if(dt>.1f)dt=.1f;
    if(!s->pause){
        s->time+=dt;
        if(keys&15)s->automatic=0;
        if(s->automatic){s->x=-1.2f+1.6f*sinf(s->time*.42f);s->z=-1.6f+.7f*cosf(s->time*.42f);s->yaw=-s->time*.42f;}
        else {
            int dx=!!(keys&ROOM_KEYS_RIGHT)-!!(keys&ROOM_KEYS_LEFT),dz=!!(keys&ROOM_KEYS_UP)-!!(keys&ROOM_KEYS_DOWN);
            s->x+=dx*dt*2;s->z+=dz*dt*2;
            if(dx||dz)s->yaw=atan2f(-(float)dx,-(float)dz);
            if(s->x<-5)s->x=-5;
            if(s->x>4)s->x=4;
            if(s->z<-4)s->z=-4;
            if(s->z>2)s->z=2;
        }
    }
    s->previous=keys;
}
int room_assets(room_upload_fn upload,void *ctx,room_geometry_info *info){
    memset(room,0,sizeof room);nb=rnv=rnf=env=enf=0;overflow=0;textures();
    /* A cutaway room: tiles provide both a readable grid and vertices for local light. */
    for(int z=0;z<6;z++)for(int x=0;x<8;x++){
        float a=-8+x*2,b=-6+z*2;
        quad((vec){a,0,b},(vec){a+2,0,b},(vec){a+2,0,b+2},(vec){a,0,b+2},(vec){0,1,0},0);
    }
    for(int y=0;y<3;y++)for(int x=0;x<8;x++){
        float a=-8+x*2,b=y*2;
        quad((vec){a,b,6},(vec){a+2,b,6},(vec){a+2,b+2,6},(vec){a,b+2,6},(vec){0,0,-1},1);
    }
    for(int y=0;y<3;y++)for(int z=0;z<6;z++){
        float a=-6+z*2,b=y*2;
        quad((vec){8,b,a},(vec){8,b,a+2},(vec){8,b+2,a+2},(vec){8,b+2,a},(vec){-1,0,0},1);
    }
    /* Door, socket, lamp arm, service platform and four broad stairs. */
    quad((vec){2,0,5.95f},(vec){5.2f,0,5.95f},(vec){5.2f,4.6f,5.95f},(vec){2,4.6f,5.95f},(vec){0,0,-1},7);
    box(1.8f,2.3f,5.75f,.25f,4.6f,.3f,3);box(5.4f,2.3f,5.75f,.25f,4.6f,.3f,3);
    box(6.4f,2.1f,5.55f,1.1f,1.5f,.5f,2);
    box(3.7f,5.3f,5.3f,.25f,.25f,1.4f,2);
    box(-5.2f,.7f,3.8f,4.3f,1.4f,3.4f,2);
    for(int i=0;i<4;i++)box(-5.2f,(i+1)*.175f,.3f+i*.45f,2.2f,(i+1)*.35f,.45f,0);
    box(-5.4f,2.05f,4.2f,1.7f,1.3f,.8f,2);
    quad((vec){-6.05f,1.85f,3.78f},(vec){-4.75f,1.85f,3.78f},(vec){-4.75f,2.55f,3.78f},(vec){-6.05f,2.55f,3.78f},(vec){0,0,-1},5);
    box(5.9f,.6f,.8f,1.5f,1.2f,1.5f,4);box(6.0f,.45f,2.5f,1.1f,.9f,1.1f,4);
    quad((vec){-5.9f,4.0f,5.94f},(vec){-1.6f,4.0f,5.94f},(vec){-1.6f,5.6f,5.94f},(vec){-5.9f,5.6f,5.94f},(vec){0,0,-1},6);
    /* Cable is flat textured geometry; no costly cylinders. */
    quad((vec){1.7f,.015f,-2},(vec){1.9f,.015f,-2},(vec){1.9f,.015f,4.8f},(vec){1.7f,.015f,4.8f},(vec){0,1,0},3);
    quad((vec){1.7f,.016f,4.6f},(vec){6.4f,.016f,4.6f},(vec){6.4f,.016f,4.8f},(vec){1.7f,.016f,4.8f},(vec){0,1,0},3);
    /* Original compact teal rover, three support pods and one sensor mast. */
    uint16_t teal=rgb565(53,165,151),dark=rgb565(52,65,76),cream=rgb565(185,194,171),amber=rgb565(221,148,46);
    flat_box(0,.65f,0,1.1f,.55f,1.2f,teal,0);
    flat_box(-.65f,.23f,-.4f,.35f,.46f,.48f,dark,0);flat_box(.65f,.23f,-.4f,.35f,.46f,.48f,dark,0);flat_box(0,.23f,.65f,.42f,.46f,.46f,dark,0);
    flat_box(.22f,1.15f,0,.14f,.6f,.14f,cream,0);flat_box(.22f,1.52f,-.1f,.42f,.32f,.38f,teal,0);
    flat_box(.22f,1.52f,-.31f,.24f,.18f,.06f,amber,0);
    flat_box(0,.85f,.6f,.6f,.72f,.35f,amber,0);
    flat_box(-.62f,.88f,0,.45f,.16f,.16f,cream,0);flat_box(-.82f,.7f,-.13f,.14f,.4f,.4f,cream,0);
    flat_box(3.7f,5.22f,4.5f,1.2f,.15f,.6f,rgb565(255,211,102),1);
    if(overflow)return 1;
    memset(info,0,sizeof *info);info->batches=nb+1;
#define SEND(at,data,count) do{unsigned bytes=(unsigned)(count)*4; if(upload(ctx,(at),(const uint32_t*)(data),(count)))return 1;info->asset_bytes+=bytes;}while(0)
    SEND(TEX,texture_words,4096);SEND(PAL,palette,512);
    for(unsigned i=0;i<=nb;i++){
        SEND(RV_ON+i*VSTRIDE,room[i].on,room[i].nv*4);SEND(RV_OFF+i*VSTRIDE,room[i].off,room[i].nv*4);
        SEND(RF+i*FSTRIDE,room[i].faces,room[i].nf*2);
        info->vertices+=room[i].nv;info->triangles+=room[i].nf;
    }
    SEND(ROBOT_V,robot_v,rnv*2);SEND(ROBOT_F,robot_f,rnf*2);SEND(EMIT_V,emit_v,env*2);SEND(EMIT_F,emit_f,enf*2);
#undef SEND
    info->vertices+=rnv+env;info->triangles+=rnf+enf;return 0;
}
/* Флаг сеток комнаты: VDAC3D_STATIC при 3D API ≥ 4 (room_static_meshes), иначе 0. Вершины и грани
   комнаты после room_assets не меняются; лампа выбирает другой массив вершин (RV_ON или RV_OFF), и
   у каждого своя копия в кэше BL616. */
static uint32_t room_mesh_static;
void room_static_meshes(int on){room_mesh_static=on?VDAC3D_STATIC:0u;}
uint32_t room_frame(uint32_t *out,unsigned cap,const room_state *s,uint32_t target){
    uint32_t n=0;unsigned w,h;room_size(s,&w,&h);
#define W(x) do{if(n>=cap)return 0;out[n++]=(uint32_t)(x);}while(0)
    float pitch=-.085f,yaw=-.070f+(s->orbit?.035f*sinf(s->time*.20f):0);
    W(CMD_3D_TARGET);W(target);W(VDAC3D_TARGET_RGB565|(s->ssaa?VDAC3D_TARGET_SSAA:0));W(w|(h<<16));
    W(CMD_3D_PROJECT);W(fixed(h*1.17f));W(fixed(.4f));
    W(CMD_3D_CLEAR);W(0xff080f18u);
    W(CMD_3D_MATERIAL);W(0);W(0);W(0);W(0);W(VDAC3D_ALPHA_REF(128));
    W(CMD_3D_IDENTITY);W(CMD_3D_TRANSLATE);W(0);W(0);W(fixed(24));
    W(CMD_3D_ROTATE);W(angle(pitch));W(angle(yaw));W(0);
    W(CMD_3D_TRANSLATE);W(0);W(fixed(-2));W(0);
    for(unsigned i=0;i<=nb;i++){
        W(CMD_3D_TEXMESH);W((s->lamp?RV_ON:RV_OFF)+i*VSTRIDE);W(RF+i*FSTRIDE);W(room[i].nv|(room[i].nf<<16));W(VDAC3D_CULL|room_mesh_static);
    }
    /* Light direction follows the actual lamp position, transformed into camera space. */
    vec l=unit(sub((vec){3.7f,5.3f,4.5f},(vec){s->x,1,s->z}));
    float sy=sinf(yaw*2*PI),cy=cosf(yaw*2*PI),sp=sinf(pitch*2*PI),cp=cosf(pitch*2*PI);
    vec l1={cy*l.x+sy*l.z,l.y,-sy*l.x+cy*l.z};
    l=(vec){l1.x,cp*l1.y-sp*l1.z,sp*l1.y+cp*l1.z};
    W(CMD_3D_LIGHT);W((uint16_t)(int16_t)(l.x*16000)|((uint32_t)(uint16_t)(int16_t)(l.y*16000)<<16));
    W((uint16_t)(int16_t)(l.z*16000)|((s->lamp?120u:65u)<<16)|((s->lamp?135u:45u)<<24));
    W(CMD_3D_PUSH);W(CMD_3D_TRANSLATE);W(fixed(s->x));W(0);W(fixed(s->z));
    W(CMD_3D_ROTATE);W(0);W(angle(s->yaw/(2*PI)));W(0);
    W(CMD_3D_SCALE);W(fixed(1.5f/128));W(fixed(1.5f/128));W(fixed(1.5f/128));
    W(CMD_3D_MESH);W(ROBOT_V);W(ROBOT_F);W(rnv|(rnf<<16));W(VDAC3D_CULL|VDAC3D_STATIC|(s->light?VDAC3D_FLAT_LIGHT:0));
    W(CMD_3D_POP);
    if(s->lamp){
        W(CMD_3D_SCALE);W(fixed(1.0f/128));W(fixed(1.0f/128));W(fixed(1.0f/128));
        W(CMD_3D_MESH);W(EMIT_V);W(EMIT_F);W(env|(enf<<16));W(VDAC3D_CULL|VDAC3D_STATIC);
    }
    W(CMD_3D_RENDER);
#undef W
    return n;
}
