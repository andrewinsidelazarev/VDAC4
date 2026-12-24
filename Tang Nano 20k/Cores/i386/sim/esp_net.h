// Сеть слоя ESP на обычном компьютере — см. esp_net.c.
#pragma once
#include "pc_net.h"
#ifdef __cplusplus
extern "C" {
#endif
pc_net_t *esp_net_start(const pc_hw_t *hw);     // net_start() слоя; возвращает карту
int  esp_net_poll(void);                        // net_to_pc(): принятые кадры — в карту
void esp_net_wait(int ms);                      // подождать, пока сеть что-нибудь пришлёт
int  esp_net_active(void);
void esp_net_reset(void);                       // ПК перезапущен
void esp_net_leave(void);                       // ядро уходит
int  esp_net_stop(void);                        // слой выгружают: 1 — все задачи закончились
#ifdef __cplusplus
}
#endif
