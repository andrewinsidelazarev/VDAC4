#ifndef ROOM_SCENE_H
#define ROOM_SCENE_H
#include <stdint.h>
#define ROOM_COMMAND_WORDS 768
#define ROOM_TARGET_STRIDE 0x30000u
#define ROOM_KEYS_LEFT 1u
#define ROOM_KEYS_RIGHT 2u
#define ROOM_KEYS_UP 4u
#define ROOM_KEYS_DOWN 8u
#define ROOM_KEYS_LAMP 16u
#define ROOM_KEYS_RESET 32u
#define ROOM_KEYS_PAUSE 64u
#define ROOM_KEYS_ORBIT 128u
#define ROOM_KEYS_RES1 256u
#define ROOM_KEYS_RES2 512u
#define ROOM_KEYS_RES3 1024u
#define ROOM_KEYS_AA 2048u
#define ROOM_KEYS_LIGHT 4096u
#define ROOM_KEYS_BENCH 8192u
typedef int (*room_upload_fn)(void *, uint32_t, const uint32_t *, uint32_t);
typedef struct {
    float x,z,yaw,time;
    uint16_t previous;
    uint8_t lamp,light,pause,orbit,ssaa,resolution,automatic;
} room_state;
typedef struct {unsigned vertices,triangles,batches,asset_bytes;} room_geometry_info;
void room_reset(room_state *s);
void room_step(room_state *s,uint16_t keys,float dt);
void room_size(const room_state *s,unsigned *w,unsigned *h);
int room_assets(room_upload_fn upload,void *ctx,room_geometry_info *info);
/* Сетки комнаты помечать «не меняются» (флаг VDAC3D_STATIC у CMD_3D_TEXMESH): BL616 тогда читает их
   из RAM_G один раз и держит копию. Только при 3D API ≥ 4 (прошивка BL616 42): версия 3 на этот
   флаг отвечает ошибкой. По умолчанию выключено. */
void room_static_meshes(int on);
/* Produces only 3D commands, including RENDER. Caller owns the FT display list. */
uint32_t room_frame(uint32_t *out,unsigned capacity,const room_state *s,uint32_t target);
#endif
