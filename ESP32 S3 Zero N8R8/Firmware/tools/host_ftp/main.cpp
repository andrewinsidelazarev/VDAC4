// Нативный стенд FTP-сервера прошивки.
//
// Поднимает НАСТОЯЩИЙ FtpServer на этом ПК: разбор команд, VfsBridge, VfsClient
// и двоичный протокол — те же файлы, что собираются в прошивку. Подменено
// только «дно»: вместо Z80 за каналом стоит эмулятор Wild Commander поверх
// обычной папки (tools\host_smb\z80_sim.cpp), а Wi-Fi — сокетами Windows.
//
// Запуск:
//   host_ftp.exe <папка-корень> [порт] [пояс, часы]
//
// Местные тома (0.1.184), как у стенда SMB: ZIFI_HOST_TANG=<папка> — microSD Tang (образ FatFs в
// памяти с копией папки, «-» — пустая карта), ZIFI_HOST_USB=<папка> — флешка USB-C ESP32;
// ZIFI_HOST_*_ABSENT=1 — тома нет. ZIFI_SIM_FTP_VOLUME=<0|1|2|255> — байт тома в FTP_START
// (255 — только вопрос о томах: стенд печатает маску и запускает сервер на томе из
// ZIFI_SIM_FTP_PICK, по умолчанию 0).
//
// К нему подключается любой FTP-клиент по 127.0.0.1, вход zx / zx.

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>

#include "zifi/ftp_server.hpp"
#include "zifi/smb_server.hpp"
#include "zifi/tang_vfs.hpp"
#include "host_fatfs.hpp"
#include "zifi/z80_transport.hpp"
#include "host_serial_link.hpp"
#include "zifi/vfs_bridge.hpp"

#include "z80_sim.hpp"

namespace zifi {
namespace host {
void installCrashReporter();
}  // namespace host
}  // namespace zifi

HardwareSerial Serial;
HardwareSerial Serial0;
EspClass ESP;
WiFiClassHost WiFi;
LittleFSClass LittleFS;

namespace {

// События сервера (клиент, последняя команда) в обычную консоль. На железе
// они уходят в окно плагина по каналу.
bool printEvent(void*, uint8_t event, const uint8_t* data, uint16_t length) {
  std::string text(reinterpret_cast<const char*>(data),
                   data == nullptr ? 0 : length);
  std::printf("[EVENT %02X] %s\n", event, text.c_str());
  std::fflush(stdout);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("Использование: host_ftp.exe <папка-корень> [порт] [пояс]\n");
    return 1;
  }
  const std::string root = argv[1];
  const uint16_t port =
      argc >= 3 ? static_cast<uint16_t>(std::atoi(argv[2])) : 2121;
  const int timezoneHours = argc >= 4 ? std::atoi(argv[3]) : 0;

  zifi::host::installCrashReporter();

  WSADATA winsock = {};
  if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
    std::printf("WSAStartup не удался\n");
    return 1;
  }

  zifi::host::Z80Simulator simulator(Serial, root);
  zifi::host::SerialLink link(Serial);
  zifi::Z80Transport transport(link);
  transport.begin();

  zifi::VfsBridge bridge(transport);
  if (!bridge.begin(true)) {
    std::printf("Не удалось поднять VFS-мост\n");
    return 1;
  }

  zifi::FtpServer server(bridge, printEvent, nullptr);
  server.setTimezoneHours(static_cast<int8_t>(timezoneHours));
  // Тома, как на плате (main.cpp): источники моста с корнями шар SMB и пробы «том есть».
  if (const char* tang = std::getenv("ZIFI_HOST_TANG")) {
    std::string problem;
    if (!zifi::host::createTangCard(std::strcmp(tang, "-") == 0 ? "" : tang, 64, problem)) {
      std::printf("Карта Tang не создана: %s\n", problem.c_str());
      return 1;
    }
    static zifi::TangVfs tangVfs(zifi::host::tangVolume());
    bridge.attachLocal(zifi::SmbServer::kTangRoot, &tangVfs);
    server.setLocalVolume(zifi::FtpServer::kVolumeTang, zifi::SmbServer::kTangRoot,
                          [](void*) { return zifi::host::tangCardPresent(); }, nullptr);
    if (std::getenv("ZIFI_HOST_TANG_ABSENT") != nullptr) {
      zifi::host::setTangCardPresent(false);
    }
  }
  if (const char* usb = std::getenv("ZIFI_HOST_USB")) {
    std::string problem;
    if (!zifi::host::createUsbFlash(std::strcmp(usb, "-") == 0 ? "" : usb, 64, problem)) {
      std::printf("Флешка USB не создана: %s\n", problem.c_str());
      return 1;
    }
    static zifi::TangVfs usbVfs(zifi::host::usbVolume(), zifi::TangVfs::kUsbSerial, "USB");
    bridge.attachLocal(zifi::SmbServer::kUsbRoot, &usbVfs);
    server.setLocalVolume(zifi::FtpServer::kVolumeUsb, zifi::SmbServer::kUsbRoot,
                          [](void*) { return zifi::host::usbFlashPresent(); }, nullptr);
    if (std::getenv("ZIFI_HOST_USB_ABSENT") != nullptr) {
      zifi::host::setUsbFlashPresent(false);
    }
  }

  // Тело FTP_START, как его шлёт VDAC4FTP.WMF: [порт LE16][логин,0][пароль,0][возможности].
  // ZIFI_SIM_FTP_CAPS=<число> — байт возможностей (по умолчанию 1, как у 0.18: DELETE удаляет и
  // пустой каталог); «none» — без байта, как у плагина до 0.18.
  uint8_t payload[32] = {};
  size_t offset = 0;
  payload[offset++] = static_cast<uint8_t>(port);
  payload[offset++] = static_cast<uint8_t>(port >> 8);
  for (const char* field : {"zx", "zx"}) {
    const size_t size = std::strlen(field) + 1;
    std::memcpy(payload + offset, field, size);
    offset += size;
  }
  const char* caps = std::getenv("ZIFI_SIM_FTP_CAPS");
  if (caps == nullptr || std::strcmp(caps, "none") != 0) {
    payload[offset++] =
        static_cast<uint8_t>(caps == nullptr ? 1 : std::atoi(caps));
  }
  // Байт тома (0.1.184). 255 — как плагин 0.18: сначала вопрос о томах, затем запуск.
  const char* volume = std::getenv("ZIFI_SIM_FTP_VOLUME");
  if (volume != nullptr) {
    payload[offset++] = static_cast<uint8_t>(std::atoi(volume));
    if (zifi::FtpServer::isVolumeQuery(payload, static_cast<uint16_t>(offset))) {
      std::printf("FTP volumes mask=%u\n", server.availableVolumes());
      std::fflush(stdout);
      const char* pick = std::getenv("ZIFI_SIM_FTP_PICK");
      payload[offset - 1] = static_cast<uint8_t>(pick != nullptr ? std::atoi(pick) : 0);
    }
  }
  uint16_t actualPort = 0;
  char error[96] = {};
  if (!server.start(payload, static_cast<uint16_t>(offset), actualPort, error,
                    sizeof(error))) {
    std::printf("FTP не поднялся: %s\n", error);
    return 1;
  }
  std::printf("FTP-стенд слушает 127.0.0.1:%u, корень %s, пояс %+d, том %u\n",
              actualPort, root.c_str(), timezoneHours, server.volume());
  std::fflush(stdout);

  // Сетевая сторона — «ядро 0»: FtpServer::poll ждёт результатов VFS и сам
  // крутит сокеты. Мост исполняется на «ядре 1» — здесь это главный поток.
  std::atomic<bool> running{true};
  std::thread network([&]() {
    while (running.load()) {
      server.poll();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  while (true) {
    bridge.pollCore1();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  running = false;
  network.join();
  return 0;
}
