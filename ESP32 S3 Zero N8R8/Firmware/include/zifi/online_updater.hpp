#pragma once

#include <stddef.h>
#include <stdint.h>

#include "zifi/net_client.hpp"
#include "zifi/online_manifest.hpp"

namespace zifi {

// Этапы, которые WMF-плагин показывает пользователю во время автономного OTA.
enum OnlineUpdateStage : uint8_t {
  kOnlineUpdateManifest = 1,
  kOnlineUpdateFirmware = 2,
  kOnlineUpdateVerify = 3,
};

using OnlineUpdateProgress = bool (*)(void* context, uint8_t stage,
                                      uint8_t percent);

// Загружает firmware.sha256 и firmware.bin опубликованной ветки с сервера обновлений (board.hpp:
// ZIFI_UPDATE_HOST — с 0.1.201 Git-сервер автора платы, до того GitHub).
// Образ пишется только в неактивный OTA-раздел, а загрузочным становится после
// проверки ESP32-S3 application-заголовка и полного SHA-256.
class OnlineUpdater {
 public:
  explicit OnlineUpdater(NetClient& client);

  // Читает опубликованные версию и SHA без открытия flash на запись.
  bool check(uint8_t* scratch, size_t scratchSize,
             OnlineUpdateManifest& manifest, OnlineUpdateProgress progress,
             void* progressContext, char* error, size_t errorSize);

  bool install(uint8_t* scratch, size_t scratchSize, uint8_t digest[32],
               OnlineUpdateProgress progress, void* progressContext,
               char* error, size_t errorSize);

  // Образ firmwarePath (путь на сервере обновлений, с %-заменами) в
  // свободный OTA-раздел; загрузочным он становится, только если SHA-256
  // совпал с expectedSha. Опись читает и сверяет вызывающий: обновлятор
  // VDAC4 берёт её и образ из одного коммита (vdac4_updater).
  bool installImage(const char* firmwarePath, uint8_t* scratch,
                    size_t scratchSize, const uint8_t expectedSha[32],
                    uint8_t digest[32], OnlineUpdateProgress progress,
                    void* progressContext, char* error, size_t errorSize);

 private:
  bool loadManifest(uint8_t* scratch, size_t scratchSize,
                    OnlineUpdateManifest& manifest,
                    OnlineUpdateProgress progress, void* progressContext,
                    char* error, size_t errorSize);

  NetClient& client_;
};

}  // namespace zifi
