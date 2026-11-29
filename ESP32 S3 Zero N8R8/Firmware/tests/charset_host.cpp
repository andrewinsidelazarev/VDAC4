// Стенд zm_charset.h (через zifi/charset.h, как его включает прошивка) для tests/test_charset.py.
//
// Команды — строками со входа, ответ — строкой на выход. Байты — шестнадцатеричными парами без пробелов
// («-» — пустая строка), коды знаков — шестнадцатеричными числами, страница — 866 или 1251:
//   T стр байт      → код знака байта (0 — нет)
//   R стр код       → байт страницы для знака (-1 — нет)
//   L код           → 1/0: буква кириллицы
//   D байты         → «длина код» первого знака UTF-8 (0 0 — не UTF-8)
//   E код           → байты UTF-8 знака («-» — такого нет)
//   V байты         → 1/0: строка — верный UTF-8
//   F стр байты     → 1/0: UTF-8 верен и весь помещается в страницу
//   C стр N байты   → «итог байты»: zm_cp_to_utf8 с местом N
//   U стр N байты   → «итог байты»: zm_utf8_to_cp с местом N
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>

#include "zifi/charset.h"

namespace {

std::string fromHex(const std::string& hex) {
  std::string out;
  if (hex == "-") {
    return out;
  }
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    out += static_cast<char>(std::strtoul(hex.substr(i, 2).c_str(), nullptr, 16));
  }
  return out;
}

std::string toHex(const char* data, size_t length) {
  if (length == 0) {
    return "-";
  }
  std::string out;
  char pair[3];
  for (size_t i = 0; i < length; ++i) {
    std::snprintf(pair, sizeof pair, "%02X", static_cast<unsigned char>(data[i]));
    out += pair;
  }
  return out;
}

zm_codepage_t page(int number) { return number == 1251 ? ZM_CP1251 : ZM_CP866; }

}  // namespace

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    std::istringstream in(line);
    std::string command;
    in >> command;
    if (command == "T") {
      int p = 0;
      unsigned b = 0;
      in >> p >> std::hex >> b;
      std::printf("%X\n", static_cast<unsigned>(zm_cp_to_unicode(page(p), static_cast<uint8_t>(b))));
    } else if (command == "R") {
      int p = 0;
      unsigned long code = 0;
      in >> p >> std::hex >> code;
      std::printf("%d\n", zm_cp_from_unicode(page(p), static_cast<uint32_t>(code)));
    } else if (command == "L") {
      unsigned long code = 0;
      in >> std::hex >> code;
      std::printf("%d\n", zm_cyrillic_letter(static_cast<uint32_t>(code)));
    } else if (command == "D") {
      std::string hex;
      in >> hex;
      const std::string bytes = fromHex(hex);
      uint32_t code = 0;
      const size_t length = zm_utf8_decode(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), &code);
      std::printf("%u %X\n", static_cast<unsigned>(length), length ? static_cast<unsigned>(code) : 0u);
    } else if (command == "E") {
      unsigned long code = 0;
      in >> std::hex >> code;
      char out[4];
      const size_t length = zm_utf8_encode(static_cast<uint32_t>(code), out);
      std::printf("%s\n", toHex(out, length).c_str());
    } else if (command == "V" || command == "F") {
      int p = 0;
      if (command == "F") {
        in >> p;
      }
      std::string hex;
      in >> hex;
      const std::string text = fromHex(hex);
      std::printf("%d\n", command == "V" ? zm_utf8_valid(text.c_str()) : zm_utf8_fits(page(p), text.c_str()));
    } else if (command == "C" || command == "U") {
      int p = 0;
      size_t capacity = 0;
      std::string hex;
      in >> p >> capacity >> hex;
      const std::string text = fromHex(hex);
      char out[2048];
      std::memset(out, 0x55, sizeof out);
      const int ok = command == "C" ? zm_cp_to_utf8(page(p), text.c_str(), out, capacity)
                                    : zm_utf8_to_cp(page(p), text.c_str(), out, capacity);
      const size_t length = capacity ? std::strlen(out) : 0;
      std::printf("%d %s\n", ok, toHex(out, length).c_str());
    } else {
      std::printf("?\n");
    }
    std::fflush(stdout);
  }
  return 0;
}
