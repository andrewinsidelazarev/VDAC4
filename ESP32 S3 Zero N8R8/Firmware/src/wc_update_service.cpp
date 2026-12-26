#include "zifi/wc_update_service.hpp"

#include <Arduino.h>

#include "zifi/json_end.hpp"

#include <new>
#include <stdio.h>
#include <string.h>

namespace zifi {
namespace {

// Рукопожатие mbedTLS идёт прямо на стеке задачи, как у сетевой задачи.
constexpr uint32_t kTaskStackBytes = 16384;
constexpr UBaseType_t kTaskPriority = 2;
constexpr BaseType_t kTaskCore = 0;
constexpr uint32_t kHttpTimeoutMs = 60000;
// Сколько ждать конец тела после последней скобки JSON (0.1.200): обычно он приходит тем же пакетом.
constexpr uint32_t kTailTimeoutMs = 2000;

}  // namespace

bool NetWcFetcher::get(const char* host, const char* path, uint8_t* buffer,
                       size_t capacity, size_t& length, uint16_t& status,
                       char* error, size_t errorSize) {
  length = 0;
  status = 0;
  if (cancelled()) {
    snprintf(error, errorSize, "stopped");
    return false;
  }
  // API GitHub спрашиваем по HTTP/1.1 (0.1.199). На запрос HTTP/1.0 свежий большой ответ идёт без длины,
  // до закрытия соединения, и 26.12.2026 GitHub стал закрывать его раньше конца: дерево папки Network
  // (95 КБ) приходило оборванным на 62–74 КБ с кодом 200 — «GitHub tree: bad answer (http 200)». На
  // HTTP/1.1 тот же ответ приходит целиком, кусками (http_chunks.hpp). Файлы с
  // raw.githubusercontent.com — как прежде, HTTP/1.0: у них длина есть всегда.
  // (0.1.201) Обновление платы VDAC4 спрашивает уже не GitHub, а Git-сервер автора (Gitea,
  // board.hpp). У него и API, и файлы на одном сервере, и по имени сервера их не отличить: API — это
  // пути, которые начинаются с /api/v1/. Его ответы API идут так же: HTTP/1.1, большие — кусками.
  // Файлы этого сервера — как файлы GitHub: HTTP/1.0, длина есть всегда (проверено 26.12.2026).
  const bool api = strcmp(host, "api.github.com") == 0 || strncmp(path, "/api/v1/", 8) == 0;
  client_.setHttp11(api);
  // (0.1.200) Запросы к API идут по одному соединению: проверка обновления шлёт их 11 подряд, и
  // новое защищённое соединение на каждый стоило ~3,9 с из ~4. Файлы — как прежде, по соединению на файл.
  client_.setKeepAlive(api);
  uint32_t contentLength = 0;
  if (!client_.httpGet(host, 443, path, status, contentLength, error,
                       errorSize)) {
    client_.close();
    return false;
  }
  const uint32_t started = millis();
  // Ответ API GitHub — один JSON: чтение кончается на его последней скобке (0.1.162), не ожидая
  // закрытия соединения (json_end.hpp). Файлы — по длине или до закрытия.
  JsonEnd jsonEnd;
  bool eof = false;
  // (0.1.200) JSON кончился, а тело ответа — ещё нет: за ним идут перевод строки и конец кусков.
  // Их надо дочитать, иначе по этому соединению нельзя слать следующий запрос. Они идут не в buffer.
  bool tail = false;
  uint32_t tailStarted = 0;
  uint8_t rest[32];
  while (!eof) {
    if (cancelled()) {
      client_.close();
      snprintf(error, errorSize, "stopped");
      return false;
    }
    if (!tail && length >= capacity) {
      client_.close();
      snprintf(error, errorSize, "body too long");
      return false;
    }
    size_t received = 0;
    if (!client_.receive(tail ? rest : buffer + length, tail ? sizeof(rest) : capacity - length,
                         received, eof, error, errorSize)) {
      client_.close();
      if (tail) {
        break;                         // сам ответ уже получен целиком: потеряно только соединение
      }
      return false;
    }
    if (!tail) {
      length += received;
      size_t used = 0;
      if (api && received != 0 && jsonEnd.feed(buffer + length - received, received, used)) {
        length = length - received + used;
        if (!client_.bodyFramed()) {
          break;                       // конца тела у ответа нет: ждать больше нечего
        }
        tail = true;
        tailStarted = millis();
      }
    }
    if (received == 0 && !eof) {
      if (tail && static_cast<uint32_t>(millis() - tailStarted) >= kTailTimeoutMs) {
        client_.close();               // хвост не пришёл: ответ есть, а соединение — не оставлять
        break;
      }
      if (static_cast<uint32_t>(millis() - started) >= kHttpTimeoutMs) {
        client_.close();
        snprintf(error, errorSize, "http timeout");
        return false;
      }
      vTaskDelay(pdMS_TO_TICKS(2));
    }
  }
  if (!client_.idle()) {
    client_.close();                   // соединение не оставлено для следующего запроса
  }
  // Ответ API с кодом 200, а JSON не дошёл до последней скобки: его оборвали по дороге (0.1.199).
  // Это отказ связи, а не ответ: вызывающий спросит ещё раз, а не станет разбирать обрывок.
  if (api && status == 200 && !jsonEnd.done()) {
    client_.close();
    snprintf(error, errorSize, "answer cut short");
    return false;
  }
  return true;
}

WcUpdateService::WcUpdateService(VfsBridge& bridge, WcUpdater::EventSink sink,
                                 void* context)
    : bridge_(bridge),
      sink_(sink),
      context_(context),
      fetcher_(nullptr),
      updater_(nullptr),
      commands_(nullptr),
      task_(nullptr),
      finished_(true),
      applying_(false) {}

WcUpdateService::~WcUpdateService() { stop(1000); }

void WcUpdateService::release() {
  delete updater_;
  updater_ = nullptr;
  delete fetcher_;
  fetcher_ = nullptr;
  if (commands_ != nullptr) {
    vQueueDelete(commands_);
    commands_ = nullptr;
  }
  task_ = nullptr;
}

bool WcUpdateService::start(const uint8_t* payload, uint16_t length,
                            char* error, size_t errorSize) {
  if (task_ != nullptr) {
    snprintf(error, errorSize, "already running");
    return false;
  }
  fetcher_ = new (std::nothrow) NetWcFetcher();
  updater_ = fetcher_ == nullptr
                 ? nullptr
                 : new (std::nothrow) WcUpdater(bridge_, *fetcher_, sink_,
                                                context_);
  commands_ = xQueueCreate(2, sizeof(Command));
  if (fetcher_ == nullptr || updater_ == nullptr || commands_ == nullptr) {
    release();
    snprintf(error, errorSize, "no memory");
    return false;
  }
  if (!updater_->configure(payload, length, error, errorSize)) {
    release();
    return false;
  }
  fetcher_->setCancel(updater_->stopFlag());
  finished_ = false;
  applying_ = false;
  if (xTaskCreatePinnedToCore(taskEntry, "wc-update", kTaskStackBytes, this,
                              kTaskPriority, &task_, kTaskCore) != pdPASS) {
    finished_ = true;
    release();
    snprintf(error, errorSize, "no task");
    return false;
  }
  return true;
}

void WcUpdateService::taskEntry(void* context) {
  static_cast<WcUpdateService*>(context)->run();
}

void WcUpdateService::run() {
  // Итог проверки плагину уже сообщён событиями. Даже после ошибки сеанс
  // ждёт STOP: плагин держит на экране причину, пока пользователь не выйдет.
  updater_->check();
  Command command{};
  // Остановка проверяется и до, и после каждой команды: если STOP не влез в
  // очередь, ожидающий APPLY её не отменит.
  while (!updater_->stopRequested() &&
         xQueueReceive(commands_, &command, portMAX_DELAY) == pdTRUE) {
    if (command.kind == kCommandStop || updater_->stopRequested()) {
      break;
    }
    if (command.kind == kCommandApply) {
      updater_->apply(command.indices, command.count);
      applying_ = false;
    } else if (command.kind == kCommandSync) {
      updater_->resend();
    }
  }
  finished_ = true;
  vTaskDelete(nullptr);
}

bool WcUpdateService::apply(const uint8_t* payload, uint16_t length) {
  if (task_ == nullptr || finished_ || applying_ ||
      updater_->stopRequested() || length > WcUpdater::kMaxFiles) {
    return false;
  }
  Command command{};
  command.kind = kCommandApply;
  command.count = static_cast<uint8_t>(length);
  if (length != 0) {
    memcpy(command.indices, payload, length);
  }
  applying_ = true;
  if (xQueueSend(commands_, &command, 0) != pdTRUE) {
    applying_ = false;
    return false;
  }
  return true;
}

bool WcUpdateService::sync() {
  if (task_ == nullptr || finished_ || updater_->stopRequested()) {
    return false;
  }
  Command command{};
  command.kind = kCommandSync;
  return xQueueSend(commands_, &command, 0) == pdTRUE;
}

bool WcUpdateService::stop(uint32_t timeoutMs) {
  if (task_ == nullptr) {
    return true;
  }
  updater_->requestStop();
  Command command{};
  command.kind = kCommandStop;
  // Очередь из двух мест: STOP встанет даже за ещё не взятым APPLY.
  xQueueSend(commands_, &command, pdMS_TO_TICKS(100));
  const uint32_t started = millis();
  while (!finished_) {
    if (static_cast<uint32_t>(millis() - started) >= timeoutMs) {
      return false;  // задача ещё в обмене; память освободит следующий stop
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  // Задача удаляет себя сама сразу после finished_; даём ей это сделать.
  vTaskDelay(pdMS_TO_TICKS(20));
  release();
  return true;
}

}  // namespace zifi
