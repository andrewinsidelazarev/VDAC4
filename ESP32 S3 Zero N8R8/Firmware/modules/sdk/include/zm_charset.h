/* zm_charset.h — перекодировка текста: UTF-8, CP866 и CP1251. Общая для прошивки ESP и модулей.
 *
 * ЗАЧЕМ. На плате VDAC4 текст приходит в трёх кодировках сразу:
 *   - CP866 — «альтернативная» кодировка DOS: в ней имена на картах (Wild Commander, тома ESP через
 *     FatFs) и шрифт экрана Evo;
 *   - CP1251 — кодировка Windows: в ней пишет имена Проводник по FTP, в ней теги старых MP3, zifi.ini,
 *     набранный в Блокноте;
 *   - UTF-8 — кодировка Юникода для сети и современных программ: FileZilla, SMB, JSON, HTML.
 * Прежде у каждой части прошивки и у каждого модуля была своя таблица и свой разбор UTF-8 — с разными
 * мелкими ошибками. Здесь — одна проверенная копия (таблицы сверены с кодеками Python, тест
 * Firmware/tests/test_charset.py).
 *
 * КАК ПОДКЛЮЧАТЬ. Заголовок без своего .c: все функции «static inline», то есть код попадает прямо в
 * того, кто его включил, — в прошивку при её сборке, в модуль ESP при сборке модуля. Поэтому модулю не
 * нужны новые функции ядра (ABI) и новая прошивка. Годится и для C (модули плеера, SID, MIDI), и для C++
 * (прошивка, UNRAR4). Прошивка включает его через zifi/charset.h.
 *
 * ЧЕГО ЗДЕСЬ НЕТ. Правил: что делать со знаком, которого в кодовой странице нет («?», «_», латинская
 * замена, пропуск), решает тот, кто перекодирует, — у погоды, тегов MP3 и имён файлов они разные. Здесь
 * только инструменты: таблицы, разбор и сборка UTF-8, перевод строки целиком.
 *
 * СЛОВА. Юникод нумерует все знаки всех письменностей: «А» — U+0410, «ё» — U+0451, «№» — U+2116. Код знака
 * здесь — uint32_t. Однобайтовая кодовая страница (CP866, CP1251) — таблица из 256 байтов: 0..127 — ASCII,
 * 128..255 — свои 128 знаков. UTF-8 пишет код знака от 1 до 4 байтами: ASCII — один байт, кириллица — два.
 */
#ifndef ZM_CHARSET_H
#define ZM_CHARSET_H

#include <stddef.h>
#include <stdint.h>

/* Однобайтовые кодовые страницы */
typedef enum {
  ZM_CP866 = 0,   /* DOS, имена на картах, шрифт Evo */
  ZM_CP1251 = 1,  /* Windows */
} zm_codepage_t;

/* Таблицы: знак Юникода для байтов 0x80..0xFF. 0 — у байта знака нет (в CP1251 так у 0x98).
 * Значения сгенерированы из кодеков Python cp866 и cp1251 и проверяются тестом. */
static const uint16_t zm_cp866_high[128] = {
    0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,   /* 80: А Б В Г Д Е Ж З */
    0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,   /* 88: И Й К Л М Н О П */
    0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,   /* 90: Р С Т У Ф Х Ц Ч */
    0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,   /* 98: Ш Щ Ъ Ы Ь Э Ю Я */
    0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,   /* A0: а б в г д е ж з */
    0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,   /* A8: и й к л м н о п */
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556,   /* B0: псевдографика */
    0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B,
    0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,   /* E0: р с т у ф х ц ч */
    0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F,   /* E8: ш щ ъ ы ь э ю я */
    0x0401, 0x0451, 0x0404, 0x0454, 0x0407, 0x0457, 0x040E, 0x045E,   /* F0: Ё ё Є є Ї ї Ў ў */
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x2116, 0x00A4, 0x25A0, 0x00A0,   /* F8: ° ∙ · √ № ¤ ■ неразрывный пробел */
};

/* CP1251: 0x80..0xBF — знаки и буквы других славянских языков; 0xC0..0xFF — «А»..«я» подряд (U+0410..U+044F),
 * поэтому в таблице только первая половина. */
static const uint16_t zm_cp1251_high[64] = {
    0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021,   /* 80: Ђ Ѓ ‚ ѓ „ … † ‡ */
    0x20AC, 0x2030, 0x0409, 0x2039, 0x040A, 0x040C, 0x040B, 0x040F,   /* 88: € ‰ Љ ‹ Њ Ќ Ћ Џ */
    0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,   /* 90: ђ ‘ ’ “ ” • – — */
    0x0000, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F,   /* 98: (нет) ™ љ › њ ќ ћ џ */
    0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7,   /* A0: неразрывный пробел Ў ў Ј ¤ Ґ ¦ § */
    0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407,   /* A8: Ё © Є « ¬ мягкий перенос ® Ї */
    0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7,   /* B0: ° ± І і ґ µ ¶ · */
    0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457,   /* B8: ё № є » ј Ѕ ѕ ї */
};

/* --- UTF-8 ----------------------------------------------------------------------------------------- */

/* Разобрать один знак UTF-8 с начала text. available — сколько байтов можно читать (строке с нулём на
 * конце хватит SIZE_MAX: ноль — не байт продолжения, и обрыв на нём заметен).
 * Итог — длина знака в байтах (1..4) и его код в *code; 0 — это не UTF-8: байт продолжения без начала,
 * обрыв, «длинная» запись (тот же знак лишними байтами), суррогат UTF-16, код больше U+10FFFF.
 * Строгая проверка нужна, чтобы отличать UTF-8 от CP1251: русский текст в CP1251 верным UTF-8 почти
 * не бывает (за буквой C0..FF пришлось бы стоять байту 80..BF). */
static inline size_t zm_utf8_decode(const unsigned char* text, size_t available, uint32_t* code) {
  if (available == 0) {
    return 0;
  }
  const unsigned char lead = text[0];
  if (lead < 0x80) {
    *code = lead;
    return 1;
  }
  size_t length;
  uint32_t value;
  uint32_t minimum;
  if ((lead & 0xE0) == 0xC0) {          /* 110xxxxx — два байта */
    length = 2;
    value = lead & 0x1F;
    minimum = 0x80;
  } else if ((lead & 0xF0) == 0xE0) {   /* 1110xxxx — три */
    length = 3;
    value = lead & 0x0F;
    minimum = 0x800;
  } else if ((lead & 0xF8) == 0xF0) {   /* 11110xxx — четыре */
    length = 4;
    value = lead & 0x07;
    minimum = 0x10000;
  } else {
    return 0;                           /* байт продолжения 10xxxxxx или F8..FF */
  }
  if (length > available) {
    return 0;
  }
  for (size_t index = 1; index < length; ++index) {
    if ((text[index] & 0xC0) != 0x80) {
      return 0;                         /* ждали 10xxxxxx (ноль конца строки — тоже обрыв) */
    }
    value = (value << 6) | (text[index] & 0x3Fu);
  }
  if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
    return 0;
  }
  *code = value;
  return length;
}

/* Записать знак code в UTF-8 в out (до 4 байтов, без нуля). Итог — сколько байтов; 0 — такого знака
 * нет (суррогат, больше U+10FFFF). */
static inline size_t zm_utf8_encode(uint32_t code, char out[4]) {
  if (code < 0x80) {
    out[0] = (char)code;
    return 1;
  }
  if (code < 0x800) {
    out[0] = (char)(0xC0 | (code >> 6));
    out[1] = (char)(0x80 | (code & 0x3F));
    return 2;
  }
  if (code >= 0xD800 && code <= 0xDFFF) {
    return 0;
  }
  if (code < 0x10000) {
    out[0] = (char)(0xE0 | (code >> 12));
    out[1] = (char)(0x80 | ((code >> 6) & 0x3F));
    out[2] = (char)(0x80 | (code & 0x3F));
    return 3;
  }
  if (code <= 0x10FFFF) {
    out[0] = (char)(0xF0 | (code >> 18));
    out[1] = (char)(0x80 | ((code >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((code >> 6) & 0x3F));
    out[3] = (char)(0x80 | (code & 0x3F));
    return 4;
  }
  return 0;
}

/* Строка с нулём на конце — верный UTF-8 (чистый ASCII — тоже). 1 — да, 0 — нет. */
static inline int zm_utf8_valid(const char* text) {
  const unsigned char* p = (const unsigned char*)text;
  while (*p != 0) {
    uint32_t code;
    const size_t length = zm_utf8_decode(p, SIZE_MAX, &code);
    if (length == 0) {
      return 0;
    }
    p += length;
  }
  return 1;
}

/* --- однобайтовые кодовые страницы ----------------------------------------------------------------- */

/* Знак Юникода для байта страницы; 0 — у байта знака нет. ASCII (0..127) — как есть. */
static inline uint32_t zm_cp_to_unicode(zm_codepage_t page, uint8_t byte) {
  if (byte < 0x80) {
    return byte;
  }
  if (page == ZM_CP866) {
    return zm_cp866_high[byte - 0x80];
  }
  if (byte >= 0xC0) {
    return 0x0410u + (uint32_t)(byte - 0xC0);
  }
  return zm_cp1251_high[byte - 0x80];
}

/* Байт страницы для знака code; -1 — такого знака в странице нет. */
static inline int zm_cp_from_unicode(zm_codepage_t page, uint32_t code) {
  if (code < 0x80) {
    return (int)code;
  }
  if (code >= 0x0410 && code <= 0x044F) {            /* «А»..«я»: самые частые — без поиска */
    if (page == ZM_CP1251) {
      return (int)(0xC0 + (code - 0x0410));
    }
    return (int)(code < 0x0440 ? 0x80 + (code - 0x0410) : 0xE0 + (code - 0x0440));
  }
  if (code == 0 || code > 0xFFFF) {
    return -1;
  }
  const uint16_t* table = page == ZM_CP866 ? zm_cp866_high : zm_cp1251_high;
  const int count = page == ZM_CP866 ? 128 : 64;
  for (int index = 0; index < count; ++index) {
    if (table[index] == code) {
      return 0x80 + index;
    }
  }
  return -1;
}

/* Буква кириллицы: «А»..«я» и Ё ё Є є І і Ї ї Ґ ґ Ў ў. 1 — да. Так отличают буквы от псевдографики и
 * знаков, когда считают, в какой кодировке текст. */
static inline int zm_cyrillic_letter(uint32_t code) {
  if (code >= 0x0410 && code <= 0x044F) {
    return 1;
  }
  switch (code) {
    case 0x0401: case 0x0451:   /* Ё ё */
    case 0x0404: case 0x0454:   /* Є є */
    case 0x0406: case 0x0456:   /* І і */
    case 0x0407: case 0x0457:   /* Ї ї */
    case 0x0490: case 0x0491:   /* Ґ ґ */
    case 0x040E: case 0x045E:   /* Ў ў */
      return 1;
    default:
      return 0;
  }
}

/* Строка UTF-8 верна и каждый её знак есть в странице. 1 — да. */
static inline int zm_utf8_fits(zm_codepage_t page, const char* utf8) {
  const unsigned char* p = (const unsigned char*)utf8;
  while (*p != 0) {
    uint32_t code;
    const size_t length = zm_utf8_decode(p, SIZE_MAX, &code);
    if (length == 0 || zm_cp_from_unicode(page, code) < 0) {
      return 0;
    }
    p += length;
  }
  return 1;
}

/* --- строки целиком (с нулём на конце) ------------------------------------------------------------- */

/* Строку страницы — в UTF-8. out — capacity байтов вместе с нулём. Байт без знака — «?».
 * Итог: 1 — всё поместилось; 0 — не поместилось (в out — сколько вошло, целыми знаками, с нулём). */
static inline int zm_cp_to_utf8(zm_codepage_t page, const char* text, char* out, size_t capacity) {
  if (capacity == 0) {
    return 0;
  }
  size_t used = 0;
  for (const unsigned char* p = (const unsigned char*)text; *p != 0; ++p) {
    uint32_t code = zm_cp_to_unicode(page, *p);
    char encoded[4];
    const size_t length = zm_utf8_encode(code != 0 ? code : '?', encoded);
    if (used + length >= capacity) {
      out[used] = 0;
      return 0;
    }
    for (size_t index = 0; index < length; ++index) {
      out[used++] = encoded[index];
    }
  }
  out[used] = 0;
  return 1;
}

/* Строку UTF-8 — в страницу. Итог: 1 — всё поместилось и каждый знак в странице есть; 0 — нет (неверный
 * UTF-8, знака в странице нет или не хватило места; содержимое out тогда не годится). Своё правило для
 * отсутствующих знаков (замена, пропуск) — у того, кто зовёт: перебрать знаки zm_utf8_decode и
 * zm_cp_from_unicode. */
static inline int zm_utf8_to_cp(zm_codepage_t page, const char* utf8, char* out, size_t capacity) {
  if (capacity == 0) {
    return 0;
  }
  size_t used = 0;
  const unsigned char* p = (const unsigned char*)utf8;
  while (*p != 0) {
    uint32_t code;
    const size_t length = zm_utf8_decode(p, SIZE_MAX, &code);
    const int byte = length == 0 ? -1 : zm_cp_from_unicode(page, code);
    if (byte < 0 || used + 1 >= capacity) {
      out[used] = 0;
      return 0;
    }
    out[used++] = (char)byte;
    p += length;
  }
  out[used] = 0;
  return 1;
}

#endif /* ZM_CHARSET_H */
