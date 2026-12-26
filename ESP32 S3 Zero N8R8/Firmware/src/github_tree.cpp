#include "zifi/github_tree.hpp"
#include "zifi/charset.h"

#include <string.h>

namespace zifi {
namespace {

// Минимальный разбор JSON ровно в том объёме, что нужен ответам GitHub:
// объекты, массивы, строки с экранированием, целые числа и литералы.
// Любое нарушение синтаксиса — отказ: эталон с GitHub не угадывается.
class JsonCursor {
 public:
  JsonCursor(const char* text, size_t length)
      : position_(text), end_(text + length) {}

  void skipSpace() {
    while (position_ < end_ && (*position_ == ' ' || *position_ == '\t' ||
                                *position_ == '\r' || *position_ == '\n')) {
      ++position_;
    }
  }

  bool peek(char expected) {
    skipSpace();
    return position_ < end_ && *position_ == expected;
  }

  bool take(char expected) {
    if (!peek(expected)) {
      return false;
    }
    ++position_;
    return true;
  }

  // Строка в output (UTF-8, с нулём). output == nullptr — только пропустить.
  // Не поместилась — отказ; с overflow — не отказ: в output остаётся начало
  // строки, *overflow = true, а сама строка дочитывается до конца (путь
  // записи, которую отбор всё равно пропустит, может быть любой длины).
  bool string(char* output, size_t capacity, bool* overflow = nullptr) {
    if (!take('"')) {
      return false;
    }
    if (overflow != nullptr) {
      *overflow = false;
    }
    size_t used = 0;
    // Место кончилось: дальше символы только пропускаются.
    bool full = false;
    auto keep = [&](bool fits) {
      if (fits) {
        return true;
      }
      if (overflow == nullptr) {
        return false;
      }
      *overflow = true;
      full = true;
      return true;
    };
    while (position_ < end_) {
      char symbol = *position_++;
      if (symbol == '"') {
        if (output != nullptr) {
          output[used] = 0;
        }
        return true;
      }
      if (static_cast<unsigned char>(symbol) < 0x20) {
        return false;
      }
      if (symbol != '\\') {
        if (!full && !keep(put(output, capacity, used, symbol))) {
          return false;
        }
        continue;
      }
      if (position_ >= end_) {
        return false;
      }
      symbol = *position_++;
      switch (symbol) {
        case '"':
        case '\\':
        case '/':
          break;
        case 'b':
          symbol = '\b';
          break;
        case 'f':
          symbol = '\f';
          break;
        case 'n':
          symbol = '\n';
          break;
        case 'r':
          symbol = '\r';
          break;
        case 't':
          symbol = '\t';
          break;
        case 'u': {
          uint32_t code = 0;
          // \u0000 внутри строки дал бы C-строку короче значения: путь
          // сравнивался бы по префиксу. Такой ответ — не эталон.
          if (!hex4(code) || code == 0) {
            return false;
          }
          if (code >= 0xD800 && code <= 0xDBFF) {
            uint32_t low = 0;
            if (end_ - position_ < 2 || position_[0] != '\\' ||
                position_[1] != 'u') {
              return false;
            }
            position_ += 2;
            if (!hex4(low) || low < 0xDC00 || low > 0xDFFF) {
              return false;
            }
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
          } else if (code >= 0xDC00 && code <= 0xDFFF) {
            return false;
          }
          if (!full && !keep(putUtf8(output, capacity, used, code))) {
            return false;
          }
          continue;
        }
        default:
          return false;
      }
      if (!full && !keep(put(output, capacity, used, symbol))) {
        return false;
      }
    }
    return false;
  }

  bool number(uint64_t& value) {
    skipSpace();
    if (position_ >= end_ || *position_ < '0' || *position_ > '9') {
      return false;
    }
    // Ведущий ноль JSON разрешает только у самого числа 0.
    if (*position_ == '0' && end_ - position_ > 1 && position_[1] >= '0' &&
        position_[1] <= '9') {
      return false;
    }
    value = 0;
    while (position_ < end_ && *position_ >= '0' && *position_ <= '9') {
      const uint64_t next = value * 10U + static_cast<unsigned>(*position_ - '0');
      if (next < value) {
        return false;
      }
      value = next;
      ++position_;
    }
    // Дробь или порядок в полях, которые нам нужны, не встречаются.
    return position_ >= end_ ||
           (*position_ != '.' && *position_ != 'e' && *position_ != 'E');
  }

  bool literal(const char* word) {
    skipSpace();
    const size_t length = strlen(word);
    if (static_cast<size_t>(end_ - position_) < length ||
        memcmp(position_, word, length) != 0) {
      return false;
    }
    position_ += length;
    return true;
  }

  // Пропустить любое значение, включая вложенные объекты и массивы.
  bool skipValue(unsigned depth = 0) {
    if (depth > 32) {
      return false;
    }
    skipSpace();
    if (position_ >= end_) {
      return false;
    }
    switch (*position_) {
      case '"':
        return string(nullptr, 0);
      case '{':
        ++position_;
        if (take('}')) {
          return true;
        }
        do {
          if (!string(nullptr, 0) || !take(':') || !skipValue(depth + 1)) {
            return false;
          }
        } while (take(','));
        return take('}');
      case '[':
        ++position_;
        if (take(']')) {
          return true;
        }
        do {
          if (!skipValue(depth + 1)) {
            return false;
          }
        } while (take(','));
        return take(']');
      case 't':
        return literal("true");
      case 'f':
        return literal("false");
      case 'n':
        return literal("null");
      default:
        return skipNumber();
    }
  }

  bool atEnd() {
    skipSpace();
    return position_ >= end_;
  }

  // Число по грамматике JSON: -?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?
  bool skipNumber() {
    if (position_ < end_ && *position_ == '-') {
      ++position_;
    }
    if (position_ >= end_ || !digit(*position_)) {
      return false;
    }
    if (*position_ == '0') {
      ++position_;
    } else {
      skipDigits();
    }
    if (position_ < end_ && *position_ == '.') {
      ++position_;
      if (position_ >= end_ || !digit(*position_)) {
        return false;
      }
      skipDigits();
    }
    if (position_ < end_ && (*position_ == 'e' || *position_ == 'E')) {
      ++position_;
      if (position_ < end_ && (*position_ == '+' || *position_ == '-')) {
        ++position_;
      }
      if (position_ >= end_ || !digit(*position_)) {
        return false;
      }
      skipDigits();
    }
    return true;
  }

 private:
  static bool digit(char symbol) { return symbol >= '0' && symbol <= '9'; }

  void skipDigits() {
    while (position_ < end_ && digit(*position_)) {
      ++position_;
    }
  }

  bool hex4(uint32_t& value) {
    if (end_ - position_ < 4) {
      return false;
    }
    value = 0;
    for (int index = 0; index < 4; ++index) {
      const char digit = *position_++;
      value <<= 4;
      if (digit >= '0' && digit <= '9') {
        value |= static_cast<uint32_t>(digit - '0');
      } else if (digit >= 'a' && digit <= 'f') {
        value |= static_cast<uint32_t>(digit - 'a' + 10);
      } else if (digit >= 'A' && digit <= 'F') {
        value |= static_cast<uint32_t>(digit - 'A' + 10);
      } else {
        return false;
      }
    }
    return true;
  }

  static bool put(char* output, size_t capacity, size_t& used, char symbol) {
    if (output == nullptr) {
      return true;
    }
    if (used + 1 >= capacity) {
      return false;
    }
    output[used++] = symbol;
    return true;
  }

  // Знак — в UTF-8 (сборка общая: zifi/charset.h); false — не поместился или такого знака нет.
  static bool putUtf8(char* output, size_t capacity, size_t& used,
                      uint32_t code) {
    char bytes[4];
    const size_t count = zm_utf8_encode(code, bytes);
    if (count == 0) {
      return false;
    }
    for (size_t index = 0; index < count; ++index) {
      if (!put(output, capacity, used, bytes[index])) {
        return false;
      }
    }
    return true;
  }

  const char* position_;
  const char* end_;
};

// Прочитать ключ объекта. Нужные здесь ключи короткие. Ключ длиннее места — чужой: он читается до
// конца и возвращается пустым, так что ни с одним нужным не совпадёт, а его значение вызывающий
// пропустит. До 0.1.201 длинный ключ был отказом всего разбора: у GitHub таких не было, а у Gitea в
// ответе о ветке есть «effective_branch_protection_name».
bool readKey(JsonCursor& json, char* key, size_t capacity) {
  bool overflow = false;
  if (!json.string(key, capacity, &overflow)) {
    return false;
  }
  if (overflow) {
    key[0] = 0;
  }
  return json.take(':');
}

bool isHex40(const char* text) {
  if (strlen(text) != 40) {
    return false;
  }
  uint8_t digest[Sha1::kDigestSize];
  return parseSha1Hex(text, digest);
}

// Путь git: непустой, без ведущего '/', без пустых частей и без «.»/«..».
bool pathIsSafe(const char* path) {
  if (path[0] == 0 || path[0] == '/') {
    return false;
  }
  const char* part = path;
  for (;;) {
    const char* slash = strchr(part, '/');
    const size_t length = slash == nullptr ? strlen(part)
                                           : static_cast<size_t>(slash - part);
    if (length == 0 || (length == 1 && part[0] == '.') ||
        (length == 2 && part[0] == '.' && part[1] == '.')) {
      return false;
    }
    for (size_t index = 0; index < length; ++index) {
      const unsigned char symbol = static_cast<unsigned char>(part[index]);
      if (symbol < 0x20 || symbol == '\\') {
        return false;
      }
    }
    if (slash == nullptr) {
      return true;
    }
    part = slash + 1;
  }
}

}  // namespace

bool parseGitRefCommit(const char* json, size_t length, char commit[41]) {
  if (json == nullptr || commit == nullptr) {
    return false;
  }
  JsonCursor cursor(json, length);
  if (!cursor.take('{')) {
    return false;
  }
  bool found = false;
  char key[16];
  if (!cursor.peek('}')) {
    do {
      if (!readKey(cursor, key, sizeof(key))) {
        return false;
      }
      if (strcmp(key, "object") != 0) {
        if (!cursor.skipValue()) {
          return false;
        }
        continue;
      }
      if (!cursor.take('{')) {
        return false;
      }
      char type[16] = {};
      char sha[48] = {};
      if (!cursor.peek('}')) {
        do {
          if (!readKey(cursor, key, sizeof(key))) {
            return false;
          }
          if (strcmp(key, "sha") == 0) {
            if (!cursor.string(sha, sizeof(sha))) {
              return false;
            }
          } else if (strcmp(key, "type") == 0) {
            if (!cursor.string(type, sizeof(type))) {
              return false;
            }
          } else if (!cursor.skipValue()) {
            return false;
          }
        } while (cursor.take(','));
      }
      if (!cursor.take('}') || strcmp(type, "commit") != 0 || !isHex40(sha)) {
        return false;
      }
      memcpy(commit, sha, 41);
      found = true;
    } while (cursor.take(','));
  }
  return cursor.take('}') && cursor.atEnd() && found;
}

// Ответ Gitea о ветке: нужен только commit.id. Остальное (имя ветки, текст и автор коммита, защита
// ветки) пропускается, но синтаксис JSON проверяется весь — как и у остальных разборов.
bool parseGitBranchCommit(const char* json, size_t length, char commit[41]) {
  if (json == nullptr || commit == nullptr) {
    return false;
  }
  JsonCursor cursor(json, length);
  if (!cursor.take('{')) {
    return false;
  }
  bool found = false;
  char key[16];
  if (!cursor.peek('}')) {
    do {
      if (!readKey(cursor, key, sizeof(key))) {
        return false;
      }
      if (strcmp(key, "commit") != 0) {
        if (!cursor.skipValue()) {
          return false;
        }
        continue;
      }
      if (!cursor.take('{')) {
        return false;
      }
      char id[48] = {};
      if (!cursor.peek('}')) {
        do {
          if (!readKey(cursor, key, sizeof(key))) {
            return false;
          }
          if (strcmp(key, "id") == 0) {
            if (!cursor.string(id, sizeof(id))) {
              return false;
            }
          } else if (!cursor.skipValue()) {
            return false;
          }
        } while (cursor.take(','));
      }
      if (!cursor.take('}') || !isHex40(id)) {
        return false;
      }
      memcpy(commit, id, 41);
      found = true;
    } while (cursor.take(','));
  }
  return cursor.take('}') && cursor.atEnd() && found;
}

bool parseGitTree(const char* json, size_t length, GitTreeEntry* entries,
                  size_t capacity, size_t& count, bool& truncated) {
  return parseGitTree(json, length, entries, capacity, count, truncated,
                      nullptr, nullptr);
}

bool parseGitTree(const char* json, size_t length, GitTreeEntry* entries,
                  size_t capacity, size_t& count, bool& truncated,
                  GitTreeFilter filter, void* context) {
  count = 0;
  truncated = true;
  if (json == nullptr || entries == nullptr) {
    return false;
  }
  JsonCursor cursor(json, length);
  if (!cursor.take('{')) {
    return false;
  }
  bool haveTree = false;
  bool haveTruncated = false;
  char key[16];
  if (!cursor.peek('}')) {
    do {
      if (!readKey(cursor, key, sizeof(key))) {
        return false;
      }
      if (strcmp(key, "truncated") == 0) {
        if (cursor.literal("true")) {
          truncated = true;
        } else if (cursor.literal("false")) {
          truncated = false;
        } else {
          return false;
        }
        haveTruncated = true;
        continue;
      }
      if (strcmp(key, "tree") != 0) {
        if (!cursor.skipValue()) {
          return false;
        }
        continue;
      }
      if (!cursor.take('[')) {
        return false;
      }
      haveTree = true;
      if (cursor.take(']')) {
        continue;
      }
      do {
        if (!cursor.take('{')) {
          return false;
        }
        GitTreeEntry entry;
        char type[16] = {};
        char sha[48] = {};
        bool haveSize = false;
        bool havePath = false;
        // Путь не поместился в запись: с отбором это ещё не отказ.
        bool longPath = false;
        if (!cursor.peek('}')) {
          do {
            if (!readKey(cursor, key, sizeof(key))) {
              return false;
            }
            if (strcmp(key, "path") == 0) {
              if (!cursor.string(entry.path, sizeof(entry.path),
                                 filter != nullptr ? &longPath : nullptr)) {
                return false;
              }
              havePath = true;
            } else if (strcmp(key, "type") == 0) {
              // Тип и SHA чужих записей при отборе не нужны: длинное
              // значение не отказ, а запись всё равно проверяется ниже,
              // если её отберут.
              bool longType = false;
              if (!cursor.string(type, sizeof(type),
                                 filter != nullptr ? &longType : nullptr)) {
                return false;
              }
              if (longType) {
                type[0] = 0;
              }
            } else if (strcmp(key, "sha") == 0) {
              bool longSha = false;
              if (!cursor.string(sha, sizeof(sha),
                                 filter != nullptr ? &longSha : nullptr)) {
                return false;
              }
              if (longSha) {
                sha[0] = 0;
              }
            } else if (strcmp(key, "size") == 0) {
              uint64_t size = 0;
              if (!cursor.number(size) || size > 0xFFFFFFFFULL) {
                return false;
              }
              entry.size = static_cast<uint32_t>(size);
              haveSize = true;
            } else if (!cursor.skipValue()) {
              return false;
            }
          } while (cursor.take(','));
        }
        if (!cursor.take('}')) {
          return false;
        }
        if (strcmp(type, "commit") == 0) {
          continue;  // подмодуль: у него нет содержимого в этом дереве
        }
        const bool blob = strcmp(type, "blob") == 0;
        if (filter != nullptr) {
          // Отбор смотрит и на обрезанный путь: если начала хватило, чтобы
          // запись подошла, — нужный путь не поместился, и это отказ.
          if (!havePath || !filter(context, entry.path, !blob)) {
            continue;
          }
          if (longPath) {
            return false;
          }
        }
        if ((!blob && strcmp(type, "tree") != 0) || !havePath ||
            !pathIsSafe(entry.path) || !isHex40(sha) ||
            (blob && !haveSize)) {
          return false;
        }
        parseSha1Hex(sha, entry.sha);
        entry.directory = !blob;
        if (!blob) {
          entry.size = 0;
        }
        if (count >= capacity) {
          return false;
        }
        entries[count++] = entry;
      } while (cursor.take(','));
      if (!cursor.take(']')) {
        return false;
      }
    } while (cursor.take(','));
  }
  return cursor.take('}') && cursor.atEnd() && haveTree && haveTruncated;
}

bool encodeGitTreeDir(const char* path, char* output, size_t capacity) {
  if (path == nullptr || output == nullptr || capacity == 0) {
    return false;
  }
  static const char kDigits[] = "0123456789ABCDEF";
  size_t used = 0;
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(path); *p != 0; ++p) {
    const bool plain = (*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                       *p == '-' || *p == '_' || *p == '.' || *p == '~';
    if (used + (plain ? 1 : 3) >= capacity) {
      return false;
    }
    if (plain) {
      output[used++] = static_cast<char>(*p);
    } else {
      output[used++] = '%';
      output[used++] = kDigits[*p >> 4];
      output[used++] = kDigits[*p & 0x0F];
    }
  }
  output[used] = 0;
  return true;
}

}  // namespace zifi
