// Стенд HttpChunks (0.1.199): тело ответа HTTP/1.1 кусками → само тело, при любой нарезке потока.
// Параметр — файл с настоящим ответом сервера, как его даёт «curl --raw» (кусками), и файл с тем же
// телом без кусков: тогда сверяется и он.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "zifi/http_chunks.hpp"

static int failures = 0;

static void check(bool ok, const char* what) {
  if (!ok) {
    printf("FAIL %s\n", what);
    ++failures;
  }
}

// свои случайные числа: одни и те же на любом компьютере
static uint32_t seed = 12345;
static uint32_t rnd(uint32_t below) {
  seed = seed * 1664525U + 1013904223U;
  return (seed >> 8) % below;
}

struct Result {
  bool ok = true;       // запись кусками верна
  bool done = false;    // конец тела получен
  std::string body;
};

// поток — приёмнику порциями: step байт или, если step == 0, случайной длины 1…97
static Result decode(const std::string& stream, size_t step) {
  Result result;
  zifi::HttpChunks chunks;
  size_t at = 0;
  while (at < stream.size() && result.ok) {
    size_t n = step != 0 ? step : 1 + rnd(97);
    if (n > stream.size() - at) {
      n = stream.size() - at;
    }
    std::vector<uint8_t> part(stream.begin() + at, stream.begin() + at + n);
    size_t written = 0;
    result.ok = chunks.feed(part.data(), n, written);
    check(written <= n, "body is never longer than the stream");
    result.body.append(reinterpret_cast<const char*>(part.data()), written);
    at += n;
  }
  result.done = chunks.done();
  return result;
}

// записать тело кусками случайной длины; extra — с дополнениями после длины и строками после конца
static std::string encode(const std::string& body, bool extra) {
  std::string out;
  size_t at = 0;
  while (at < body.size()) {
    size_t n = 1 + rnd(extra ? 5000 : 70000);
    if (n > body.size() - at) {
      n = body.size() - at;
    }
    char head[48];
    snprintf(head, sizeof(head), rnd(2) != 0 ? "%zx" : "%zX", n);
    out += head;
    if (extra && rnd(3) == 0) {
      out += ";name=value";
    }
    out += "\r\n";
    out.append(body, at, n);
    out += "\r\n";
    at += n;
  }
  out += extra ? "0\r\nX-Sum: 1\r\nX-More: 2\r\n\r\n" : "0\r\n\r\n";
  return out;
}

static bool readFile(const char* name, std::string& out) {
  FILE* file = fopen(name, "rb");
  if (file == nullptr) {
    return false;
  }
  char part[65536];
  size_t n;
  while ((n = fread(part, 1, sizeof(part), file)) > 0) {
    out.append(part, n);
  }
  fclose(file);
  return true;
}

int main(int argc, char** argv) {
  // 1. Любое тело, любые куски, любая нарезка потока.
  for (int round = 0; round < 60; ++round) {
    std::string body;
    const size_t size = round == 0 ? 0 : round == 1 ? 1 : rnd(200000);
    for (size_t i = 0; i < size; ++i) {
      body += static_cast<char>(rnd(256));     // и CR, и LF, и цифры: тело — любые байты
    }
    const std::string stream = encode(body, round % 2 == 1);
    for (size_t step : {0u, 1u, 2u, 5u, 1460u, 65536u}) {
      if (step == 1 && size > 20000) {
        continue;                              // по байту — только короткие: иначе стенд идёт минуты
      }
      const Result got = decode(stream, step);
      check(got.ok && got.done, "a whole body decodes and ends");
      check(got.body == body, "the body is the same");
      // за концом — мусор: его не берём
      const Result more = decode(stream + "GARBAGE", step);
      check(more.ok && more.done && more.body == body, "bytes after the end are not the body");
    }
    // 2. Оборванный поток: конца нет, сколько бы ни пришло (кроме самого целого).
    for (int cut = 0; cut < 6 && !stream.empty(); ++cut) {
      const size_t keep = rnd(static_cast<uint32_t>(stream.size()));
      const Result got = decode(stream.substr(0, keep), 0);
      check(got.ok && !got.done, "a cut stream never ends");
      check(body.compare(0, got.body.size(), got.body) == 0, "what came is the beginning of the body");
    }
  }
  // 3. Это не куски.
  check(!decode("{\"a\":1}", 3).ok, "plain JSON is not chunks");
  check(!decode("\r\n5\r\nhello\r\n0\r\n\r\n", 0).ok, "no length at the start");
  check(!decode("5\nhello\r\n0\r\n\r\n", 0).ok, "LF without CR after the length");
  check(!decode("5\r\nhelloXX0\r\n\r\n", 0).ok, "no CR LF after the chunk");
  check(!decode("5\r\nhelloX\n0\r\n\r\n", 0).ok, "not CR before LF after the chunk");
  check(!decode("5\r\nhello\rX0\r\n\r\n", 0).ok, "not LF after CR after the chunk");
  check(!decode("123456789\r\n", 0).ok, "nine digits of length");
  check(!decode("5 5\nhello", 1).ok, "LF inside the length line");
  check(decode("5  \r\nhello\r\n0\r\n\r\n", 1).body == "hello", "spaces after the length");
  const Result empty = decode("0\r\n\r\n", 1);
  check(empty.ok && empty.done && empty.body.empty(), "empty body");
  check(!decode("0\r\n", 1).done, "the last chunk without the empty line is not the end");

  // 4. Настоящий ответ сервера.
  if (argc == 3) {
    std::string raw, plain;
    if (!readFile(argv[1], raw) || !readFile(argv[2], plain)) {
      printf("FAIL cannot read %s or %s\n", argv[1], argv[2]);
      return 1;
    }
    for (size_t step : {0u, 7u, 1460u, 4096u, 1u << 20}) {
      const Result got = decode(raw, step);
      check(got.ok && got.done && got.body == plain, "the real answer");
    }
    printf("real answer: %zu bytes in chunks, %zu bytes of body\n", raw.size(), plain.size());
  }
  if (failures == 0) {
    printf("OK\n");
  }
  return failures == 0 ? 0 : 1;
}
