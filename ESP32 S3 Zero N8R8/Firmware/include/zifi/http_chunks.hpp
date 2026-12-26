#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace zifi {

// Тело ответа HTTP/1.1, переданное кусками (Transfer-Encoding: chunked, RFC 9112, раздел 7.1) → само
// тело (0.1.199).
//
// ЗАЧЕМ. До 0.1.199 обновление спрашивало GitHub по HTTP/1.0. У такого ответа, пока он не лёг в кэш
// GitHub, нет длины: конец тела — закрытие соединения. 26.12.2026 GitHub стал закрывать его раньше, чем
// отдаст всё: дерево папки Network (95 426 байтов) четыре раза из четырёх пришло оборванным на 62–74 КБ,
// а код ответа — 200. Разбор обрывка не проходил, и VDAC4 Online Update писал «GitHub tree: bad answer
// (http 200)». На запрос HTTP/1.1 тот же свежий ответ приходит целиком и кусками. У кусков конец
// записан явно, поэтому оборванный ответ за целый уже не принять.
//
// КАК ЗАПИСАНО ТЕЛО КУСКАМИ. Перед каждым куском — его длина шестнадцатеричным числом и CR LF, после
// куска — ещё CR LF. Кусок длины 0 — последний; за ним могут идти строки-дополнения и пустая строка:
//
//     1A3F\r\n <0x1A3F байтов тела> \r\n
//     800\r\n  <0x800 байтов тела>  \r\n
//     0\r\n \r\n
//
// После длины до конца строки сервер вправе дописать «;имя=значение» — это пропускается.
class HttpChunks {
 public:
  void reset() { *this = HttpChunks(); }

  // Принять следующие байты потока и оставить в начале того же буфера только байты тела: written — сколько
  // их вышло (может быть и 0: пришла одна служебная строка). Поток режется как угодно — хоть по байту.
  // false — это не запись кусками (в длине не цифра, нет CR LF): такому ответу верить нельзя.
  // Байты за концом тела не берутся.
  bool feed(uint8_t* data, size_t length, size_t& written) {
    written = 0;
    for (size_t i = 0; i < length; ++i) {
      const uint8_t c = data[i];
      switch (state_) {
        case State::kSize: {
          const int digit = c >= '0' && c <= '9'   ? c - '0'
                            : c >= 'a' && c <= 'f' ? c - 'a' + 10
                            : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                   : -1;
          if (digit >= 0) {
            if (digits_ == 8) {
              return false;                    // длиннее 4 ГБ: это уже не длина куска
            }
            left_ = left_ << 4 | static_cast<uint32_t>(digit);
            ++digits_;
          } else if (digits_ == 0) {
            return false;                      // длины нет вовсе
          } else if (c == '\r') {
            state_ = State::kSizeLf;
          } else if (c == ';' || c == ' ' || c == '\t') {
            state_ = State::kExtension;
          } else {
            return false;
          }
          break;
        }
        case State::kExtension:
          if (c == '\r') {
            state_ = State::kSizeLf;
          } else if (c == '\n') {
            return false;
          }
          break;
        case State::kSizeLf:
          if (c != '\n') {
            return false;
          }
          state_ = left_ != 0 ? State::kData : State::kTrailer;
          break;
        case State::kData: {
          // сразу весь кусок, сколько его есть в этих байтах; место назначения всегда не дальше источника
          size_t run = length - i;
          if (run > left_) {
            run = left_;
          }
          memmove(data + written, data + i, run);
          written += run;
          left_ -= static_cast<uint32_t>(run);
          i += run - 1;
          if (left_ == 0) {
            state_ = State::kDataCr;
          }
          break;
        }
        case State::kDataCr:
          if (c != '\r') {
            return false;
          }
          state_ = State::kDataLf;
          break;
        case State::kDataLf:
          if (c != '\n') {
            return false;
          }
          state_ = State::kSize;
          digits_ = 0;
          break;
        case State::kTrailer:                  // начало строки после последнего куска
          state_ = c == '\r' ? State::kEndLf : State::kTrailerLine;
          break;
        case State::kTrailerLine:              // строка-дополнение: до её конца
          if (c == '\r') {
            state_ = State::kTrailerLf;
          }
          break;
        case State::kTrailerLf:
          if (c != '\n') {
            return false;
          }
          state_ = State::kTrailer;
          break;
        case State::kEndLf:                    // пустая строка — конец ответа
          if (c != '\n') {
            return false;
          }
          state_ = State::kDone;
          break;
        case State::kDone:
          return true;
      }
    }
    return true;
  }

  // Последний кусок и пустая строка за ним получены: тело целое.
  bool done() const { return state_ == State::kDone; }

 private:
  enum class State : uint8_t {
    kSize, kExtension, kSizeLf, kData, kDataCr, kDataLf, kTrailer, kTrailerLine, kTrailerLf, kEndLf, kDone
  };
  State state_ = State::kSize;
  uint32_t left_ = 0;                          // сколько байтов куска ещё не пришло
  uint8_t digits_ = 0;                         // сколько цифр длины уже прочитано
};

}  // namespace zifi
