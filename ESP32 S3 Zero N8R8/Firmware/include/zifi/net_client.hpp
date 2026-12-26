#pragma once

#include <WiFi.h>
#include <WiFiClientSecure.h>

#include <stddef.h>
#include <stdint.h>

#include "zifi/http_chunks.hpp"

namespace zifi {

// Один исходящий TCP-клиент. HTTP-заголовок разбирается на ESP, а тело остаётся
// в TCP и вытягивается Z80 командами NET_RECV.
// Все методы вызываются только сетевой задачей ядра 0.
class NetClient {
 public:
  NetClient();

  bool open(const char* host, uint16_t port, char* error, size_t errorSize);
  bool sendAll(const uint8_t* data, size_t length,
               char* error, size_t errorSize);
  bool receive(uint8_t* output, size_t limit, size_t& received, bool& eof,
               char* error, size_t errorSize);
  bool httpGet(const char* host, uint16_t port, const char* path,
               uint16_t& statusCode, uint32_t& contentLength,
               char* error, size_t errorSize);
  // Спрашивать по HTTP/1.1 и принимать тело кусками (0.1.199, http_chunks.hpp). Включает его только
  // обновление для api.github.com: на HTTP/1.0 GitHub обрывает большие свежие ответы. У всех прочих —
  // программ Z80, файлов raw.githubusercontent.com — запрос прежний, HTTP/1.0, байт в байт.
  // С HTTP/1.1 оборванное тело — отказ «connection lost», а не «конец тела».
  void setHttp11(bool on) { http11_ = on; }
  // Не закрывать соединение после ответа, а следующий запрос к тому же серверу слать по нему же
  // (0.1.200; только вместе с setHttp11). Проверка обновления шлёт GitHub 11 запросов подряд, и на
  // каждый уходило ~3,9 с — почти всё на новое защищённое соединение (журнал платы 26.12.2026:
  // «GitHub list 42965 ms (11 requests)»). По готовому соединению запрос — доли секунды.
  // Соединение остаётся, только если конец тела известен: длина или куски. Сервер успел закрыть его,
  // пока оно простаивало, — httpGet сам соединяется заново и повторяет запрос.
  void setKeepAlive(bool on) {
    keepAlive_ = on;
    if (!on && idle_) {
      close();
    }
  }
  // Ответ получен целиком, соединение оставлено для следующего запроса.
  bool idle() const { return idle_; }
  // У тела текущего ответа есть явный конец (длина или куски): его можно дочитать, не дожидаясь
  // закрытия соединения.
  bool bodyFramed() const { return bodyActive_ && (bodyLengthKnown_ || chunked_); }
  bool probe(const char* host, uint16_t port, uint16_t& elapsedMs);
  void setProxy(const char* host, uint16_t port);
  void clearProxy();
  bool proxyEnabled() const { return proxyEnabled_; }
  const char* proxyHost() const { return proxyHost_; }
  uint16_t proxyPort() const { return proxyPort_; }
  void close();
  bool active();

 private:
  bool openTls(const char* host, uint16_t port,
               char* error, size_t errorSize);
  bool applyRedirect(uint16_t& port, bool& useTls,
                     char* error, size_t errorSize);
  bool readHttpHeader(uint16_t& statusCode, uint32_t& contentLength,
                      char* error, size_t errorSize);
  bool tlsPeerClosed() const;
  void finishBody();

  WiFiClient client_;
  WiFiClientSecure secureClient_;
  WiFiClient* transport_;
  bool transportTls_;
  bool caBundleLoaded_;
  bool bodyActive_;
  bool bodyLengthKnown_;
  uint32_t bodyExpected_;
  uint32_t bodyReceived_;
  uint32_t bodyLastActivityMs_;
  bool http11_;                 // запросы — HTTP/1.1 (setHttp11)
  bool chunked_;                // тело этого ответа идёт кусками
  bool keepAlive_;              // соединение оставлять для следующего запроса (setKeepAlive)
  bool reusable_;               // это соединение после тела можно оставить
  bool idle_;                   // тело получено, соединение ждёт следующего запроса
  bool serverCloses_;           // сервер сказал «Connection: close»
  uint16_t alivePort_;          // порт оставленного соединения (сервер — в httpHost_)
  HttpChunks chunks_;
  char proxyHost_[128];
  uint16_t proxyPort_;
  bool proxyEnabled_;
  // Крупные HTTP-буферы живут в объекте, а не на стеке сетевой задачи: поверх
  // httpGet на том же стеке выполняется ресурсоёмкое TLS-рукопожатие mbedTLS.
  char httpHeader_[2049];
  char httpHost_[128];
  char httpPath_[384];
  char httpRequest_[640];
  char redirectLocation_[512];
};

}  // namespace zifi
