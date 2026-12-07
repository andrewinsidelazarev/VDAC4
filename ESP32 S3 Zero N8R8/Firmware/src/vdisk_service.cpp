// Служба виртуального диска VDAC4 VFS — см. zifi/vdisk_service.hpp
#include "zifi/vdisk_service.hpp"

#include <atomic>
#include <new>
#include <stdlib.h>
#include <string.h>

#include "zifi/board.hpp"
#include "zifi/bringup_log.hpp"
#include "zifi/vdisk.hpp"
#include "zifi/vdisk_sources.hpp"
#if ZIFI_HAS_SPI_LINK
#include "zifi/tang_sd.hpp"
#endif
#if ZIFI_HAS_USB_DRIVE
#include "zifi/usb_drive.hpp"
#endif

// Плата VDAC4 — с каналом к Tang: без источника TANG том пуст, а INFO отвечает «не готов»
#if defined(ZIFI_BOARD_VDAC4) && ZIFI_BOARD_VDAC4 && !ZIFI_HAS_SPI_LINK
#error "VDAC4 VFS: на плате VDAC4 нет ZIFI_HAS_SPI_LINK — источник TANG не соберётся"
#endif

namespace zifi {
namespace vdisk_service {

namespace {

// Столько Z80 может не вести обмен посреди серии секторов, прежде чем служба её бросит.
constexpr uint32_t kSectorQuietMs = 3000;
// Серия дольше — в журнал (обычно 16 секторов — десятки мс); брошенная и с отказом — всегда.
constexpr uint32_t kSlowSeriesMs = 250;
// Том USB Flash: столько тишины после записи сектора — и файл, в который писали, дописывается
// (закрыт, время поставлено, хвост последнего сектора снят): WC кончил копировать.
constexpr uint32_t kFlushQuietMs = 1000;

void put32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
uint32_t get32(const uint8_t* p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// Флешка — SD2 у WC (режим 2): шара SMB «USB» тогда прячется (0.1.171) — WC пишет в её файлы через
// свой том, и правки по сети ему посреди работы видеть нельзя. atomic: пишет ядро 1, читает задача SMB.
std::atomic<bool> g_usbHeld{false};

struct State {
  vdisk::Volume volume;
  vdisk::Volume usbVolume;       // режим 2: флешка ESP с записью (0.1.148)
#if ZIFI_HAS_SPI_LINK
  vdisk_sources::TangSource tang;
#endif
#if ZIFI_HAS_USB_DRIVE
  vdisk_sources::UsbSource usb;
  vdisk_sources::UsbSource usbWritable;   // свой открытый файл: не мешает чтению тома VFS
#endif
  bool configured = false;
  bool raw = false;              // режим 1: SD2 — сама карта Tang
  bool usbMode = false;          // режим 2: SD2 — том флешки с записью
  bool usbDirty = false;         // в том флешки писали, файл не дописан
  uint32_t lastWriteMs = 0;
  uint8_t seriesStatus = 0;                 // серия WRITE (0.1.150): первый отказ с её начала
  uint32_t lba = UINT32_MAX;     // собранный сектор
  uint8_t sector[vdisk::kSectorSize];
  uint8_t mode() const { return raw ? 1 : usbMode ? 2 : 0; }
  vdisk::Volume& active() { return usbMode ? usbVolume : volume; }
  void setup() {
    if (configured) return;
    vdisk::Source* sources[] = {
#if ZIFI_HAS_SPI_LINK
        &tang,
#endif
#if ZIFI_HAS_USB_DRIVE
        &usb,
#endif
        nullptr};
    volume.configure(sources, sizeof sources / sizeof sources[0] - 1);
#if ZIFI_HAS_USB_DRIVE
    usbVolume.configureWritable(&usbWritable);
#endif
    configured = true;
  }
  uint8_t flags(bool dma) {
    const uint8_t base = raw ? (kFlagReady | kFlagRaw) : usbMode ? (usbVolume.flags() | kFlagUsb) : volume.flags();
    return base | kFlagReadN | kFlagWriteN | (dma ? kFlagReadDma : 0);
  }
  uint32_t sectors() {
#if ZIFI_HAS_SPI_LINK
    if (raw) return tang_sd::rawSectors();
#endif
    return active().sectorCount();
  }
  bool readSector(uint32_t at, uint8_t* out) {
#if ZIFI_HAS_SPI_LINK
    if (raw) return tang_sd::rawRead(at, out);
#endif
    return active().read(at, out);
  }
  // Режим 0 после 1: карта могла измениться — дерево тома собрать заново
  void leaveRaw() {
#if ZIFI_HAS_SPI_LINK
    if (raw) tang_sd::releaseFromWc();
#endif
    raw = false;
    volume.reset();
    lba = UINT32_MAX;
  }
  // Уход из режима 2: дописать файл; следующий вход соберёт том флешки заново
  void leaveUsb() {
    if (usbMode) {
      usbVolume.flush();
      usbVolume.reset();
    }
    usbMode = false;
    g_usbHeld = false;
    usbDirty = false;
    lba = UINT32_MAX;
  }
};

// Состояние службы — в PSRAM, явно (0.1.191). Прежде здесь стояло «new State()» с пометкой «в
// PSRAM-куче». Но State короче 4 КБ, а такие куски malloc (и new) отдаёт из ВНУТРЕННЕЙ памяти
// (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=4096): состояние службы с запуска ESP лежало во внутренней
// памяти у всех — и у тех, кто VDAC4 VFS не включал. Трогают его цикл обмена и задачи приложений
// как обычные данные (не из прерываний), PSRAM для этого годится. Нет PSRAM — обычная память.
State* makeState() {
  void* memory = psramAlloc(sizeof(State));
  if (memory == nullptr) abort();
  return new (memory) State();
}

State& state() {
  static State* s = makeState();
  return *s;
}

}  // namespace

bool rawMode() { return state().raw; }

bool usbHeldByWc() { return g_usbHeld.load(); }

bool volumeFile(uint32_t cluster, vdisk::Source** source, std::vector<char>& where, uint64_t* size) {
  State& s = state();
  s.setup();
  return !s.raw && s.active().fileAt(cluster, source, where, size);
}

void poll(uint32_t now) {
  State& s = state();
  if (s.usbMode && s.usbDirty && now - s.lastWriteMs >= kFlushQuietMs) {
    s.usbVolume.flush();
    s.usbDirty = false;
  }
}

void handle(const PacketView& packet, Z80Transport& transport) {
  State& s = state();
  s.setup();
  uint8_t reply[1 + kReadChunk];
  switch (packet.command) {
    case kVdiskInfo: {
      reply[0] = kOk;
      reply[1] = s.flags(transport.link().sectorsAvailable());
      put32(reply + 2, s.active().generation());
      put32(reply + 6, s.sectors());
      reply[10] = static_cast<uint8_t>(s.volume.sourceCount());
      transport.send(kRespVdiskInfo, reply, 11);
      break;
    }
    case kVdiskRead: {
      uint16_t length = 1;
      reply[0] = kBadRequest;
      // 8-й байт — режим, в котором драйвер ждёт сектор (SD2 = карта Tang шлёт 1): ESP после
      // перезагрузки — снова в режиме 0, и WC получит отказ, а не сектор чужого тома
      if ((packet.length == 8 && packet.data[7] != s.mode())) {
        reply[0] = kWrongMode;
      } else if (packet.length == 7 || packet.length == 8) {
        const uint32_t lba = get32(packet.data);
        const uint16_t offset = (uint16_t)(packet.data[4] | packet.data[5] << 8);
        const uint16_t count = packet.data[6];
        if (count && count <= kReadChunk && offset + count <= vdisk::kSectorSize) {
          if (s.lba != lba || offset == 0) {   // первая часть — собрать заново
            s.lba = UINT32_MAX;
            if (s.readSector(lba, s.sector)) s.lba = lba;
          }
          if (s.lba == lba) {
            reply[0] = kOk;
            memcpy(reply + 1, s.sector + offset, count);
            length = (uint16_t)(1 + count);
          } else {
            reply[0] = kSourceFailed;
          }
        }
      }
      transport.send(kRespVdiskRead, reply, length);
      break;
    }
    case kVdiskReadN: {
      // серия секторов: по сектору — два кадра по 256 байт подряд; Z80 выбирает их по мере прихода
      uint8_t status = kBadRequest;
      if (packet.length == 6 && (packet.data[5] & kReadNDma) != 0) {
        // секторы — в очередь канала, Z80 забирает их DMA; ESP читает следующий, пока Z80
        // забирает прежний (kSectorSlots наперёд)
        ByteLink& link = transport.link();
        const uint32_t session = link.sectorSession();
        const uint32_t lba = get32(packet.data);
        const uint8_t count = packet.data[4];
        status = count == 0 ? kBadRequest
                 : (packet.data[5] & ~kReadNDma) != s.mode() ? kWrongMode
                 : link.sectorsAvailable() ? kOk : kSourceFailed;
        // для журнала: сколько шла серия и сколько из этого — чтение карты (с ожиданием моста)
        const uint32_t started = millis();
        uint32_t cardMs = 0, slowest = 0, pushed = 0;
        const char* end = nullptr;
        for (uint8_t i = 0; status == kOk && i < count; ++i) {
          s.lba = UINT32_MAX;
          const uint32_t r0 = millis();
          const bool read = s.readSector(lba + i, s.sector);
          const uint32_t took = millis() - r0;
          cardMs += took;
          if (took > slowest) slowest = took;
          if (!read) {
            status = kSourceFailed;
            break;
          }
          s.lba = lba + i;
          if (!link.pushSector(s.sector, session, kSectorQuietMs)) {
            // Z80 серию бросила: новый сеанс (или чужой запрос) либо тишина
            end = link.sectorSession() != session ? "cancelled" : "Z80 quiet";
            break;
          }
          ++pushed;
        }
        if (status != kOk) {
          link.failSectors(session);
          end = "source failed";
        }
        const uint32_t total = millis() - started;
        if (end != nullptr || total >= kSlowSeriesMs) {
          bringupLog("vdisk", "READN %s, lba %u: %u of %u sectors in %u ms (card %u ms, slowest %u ms)",
                     end != nullptr ? end : "slow", static_cast<unsigned>(lba), static_cast<unsigned>(pushed),
                     static_cast<unsigned>(count), static_cast<unsigned>(total), static_cast<unsigned>(cardMs),
                     static_cast<unsigned>(slowest));
        }
        break;
      }
      if (packet.length == 6 && packet.data[4] != 0) {
        const uint32_t lba = get32(packet.data);
        const uint8_t count = packet.data[4];
        status = packet.data[5] != s.mode() ? kWrongMode : kOk;
        for (uint8_t i = 0; status == kOk && i < count; ++i) {
          s.lba = UINT32_MAX;
          if (!s.readSector(lba + i, s.sector)) {
            status = kSourceFailed;
            break;
          }
          s.lba = lba + i;
          if (!transport.send(kRespVdiskData, s.sector, vdisk::kSectorSize / 2) ||
              !transport.send(kRespVdiskData, s.sector + vdisk::kSectorSize / 2, vdisk::kSectorSize / 2)) {
            status = kOk;                      // Z80 не выбирает (оборвал серию): молча
            return;
          }
        }
      }
      if (status != kOk) {
        transport.send(kRespVdiskData, &status, 1);
      }
      break;
    }
    case kVdiskWrite: {
      // [lba][сектор] — ответ на каждый; [lba][флаги][сектор] — серия (0.1.150, kFlagWriteN)
      const bool series = packet.length == 5 + vdisk::kSectorSize;
      const uint8_t flags = series ? packet.data[4] : 0;
      if (series && (flags & kWriteFirst)) s.seriesStatus = kOk;
      uint8_t status = kBadRequest;
      if (series && s.seriesStatus != kOk) {
        status = s.seriesStatus;               // серия уже с отказом: дальше не писать
      } else if (packet.length == 4 + vdisk::kSectorSize || series) {
        const uint32_t lba = get32(packet.data);
        const uint8_t* sector = packet.data + (series ? 5 : 4);
        if (s.usbMode) {
          // том флешки: сектор FAT32 от WC — в операции над файлами флешки (vdisk_rw.cpp)
          s.lba = UINT32_MAX;
          status = s.usbVolume.write(lba, sector) ? kOk : kSourceFailed;
          s.usbDirty = true;
          s.lastWriteMs = millis();
        } else if (!s.raw) {
          status = kReadOnly;
        } else {
          s.lba = UINT32_MAX;                  // прежний собранный сектор мог быть этим
#if ZIFI_HAS_SPI_LINK
          status = tang_sd::rawWrite(lba, sector) ? kOk : kSourceFailed;
#else
          status = kSourceFailed;
#endif
        }
      }
      if (series) {
        if (status != kOk && s.seriesStatus == kOk) s.seriesStatus = status;
        if ((flags & kWriteLast) == 0) break;  // Z80 ответа не ждёт: следующий сектор уже идёт
        status = s.seriesStatus;
        s.seriesStatus = kOk;
      }
      reply[0] = status;
      transport.send(kRespVdiskWrite, reply, 1);
      break;
    }
    case kVdiskMode: {
      reply[0] = kBadRequest;
      if (packet.length == 1 && packet.data[0] <= 2) {
        if (packet.data[0] == 0) {
          s.leaveUsb();
          s.leaveRaw();
          reply[0] = kOk;
        } else if (packet.data[0] == 1) {
          s.leaveUsb();
#if ZIFI_HAS_SPI_LINK
          const char* problem = s.raw ? nullptr : tang_sd::holdForWc();
          s.raw = problem == nullptr;
          s.lba = UINT32_MAX;
          reply[0] = s.raw ? kOk : kNoCard;
#else
          reply[0] = kNoCard;
#endif
        } else {
          // режим 2 — флешка ESP: том FAT32 из её файлов с записью (флешка FAT32 или exFAT)
          if (s.raw) s.leaveRaw();
#if ZIFI_HAS_USB_DRIVE
          if (!s.usbMode && usbDrive().ready()) {
            s.usbVolume.reset();             // свежий снимок флешки
            s.usbMode = true;
            g_usbHeld = true;
            s.usbDirty = false;
            s.lba = UINT32_MAX;
            bringupLog("vdisk", "SD2 = USB flash, read and write");
          }
          reply[0] = s.usbMode ? kOk : kNoCard;
#else
          reply[0] = kNoCard;
#endif
        }
      }
      reply[1] = s.flags(transport.link().sectorsAvailable());
      put32(reply + 2, s.sectors());
      transport.send(kRespVdiskMode, reply, 6);
      break;
    }
    case kVdiskReset: {
      if (!s.raw) s.active().reset();       // том флешки: файл дописывается до сброса
      s.usbDirty = false;
      s.lba = UINT32_MAX;
      reply[0] = kOk;
      put32(reply + 1, s.active().generation());
      transport.send(kRespVdiskReset, reply, 5);
      break;
    }
    default:
      break;
  }
}

}  // namespace vdisk_service
}  // namespace zifi
