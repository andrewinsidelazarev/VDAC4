/* zm_charset.h должен собираться и как C: его включают модули ESP на C (плеер, SID, MIDI).
 * tests/test_charset.py компилирует этот файл компилятором C и запускает: «Привет» в CP866 → UTF-8 → CP1251. */
#include <stdio.h>
#include <string.h>

#include "zm_charset.h"

int main(void) {
  const char cp866[] = "\x8F\xE0\xA8\xA2\xA5\xE2";        /* «Привет» в CP866 */
  char utf8[32];
  char cp1251[16];
  if (!zm_cp_to_utf8(ZM_CP866, cp866, utf8, sizeof utf8) ||
      !zm_utf8_to_cp(ZM_CP1251, utf8, cp1251, sizeof cp1251)) {
    return 1;
  }
  printf("%s\n", strcmp(cp1251, "\xCF\xF0\xE8\xE2\xE5\xF2") == 0 && zm_utf8_valid(utf8) ? "ok" : "bad");
  return 0;
}
