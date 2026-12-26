#pragma once

#include <stddef.h>
#include <stdint.h>

#include "zifi/git_sha1.hpp"

namespace zifi {

// Запись дерева git из ответа GitHub API. Путь — относительно запрошенного
// каталога, с '/' между частями, в UTF-8.
struct GitTreeEntry {
  static constexpr size_t kPathSize = 128;
  char path[kPathSize] = {};
  uint8_t sha[Sha1::kDigestSize] = {};
  uint32_t size = 0;
  bool directory = false;
};

// GitHub, GET /repos/{repo}/git/ref/heads/{branch}:
// {"ref":"refs/heads/main","object":{"sha":"<40 hex>","type":"commit",...}}
bool parseGitRefCommit(const char* json, size_t length, char commit[41]);

// Gitea (0.1.201), GET /api/v1/repos/{repo}/branches/{branch} — тот же вопрос «на каком коммите
// ветка», но запрос и ответ у Gitea свои:
// {"name":"main","commit":{"id":"<40 hex>","message":...,...},"protected":false,...}
// Запроса git/ref/heads/{branch} у Gitea нет (404), а git/refs/heads/{branch} отдаёт список всех
// веток, чьё имя начинается так же, — поэтому берётся ответ о самой ветке.
bool parseGitBranchCommit(const char* json, size_t length, char commit[41]);

// GET /repos/{repo}/git/trees/{commit}:{dir}?recursive=1:
// {"sha":...,"tree":[{"path":...,"type":"blob","sha":...,"size":N},...],
//  "truncated":false}. Берутся записи "blob" и "tree"; подмодули ("commit")
// пропускаются. Слишком длинный путь или лишняя запись — отказ целиком:
// неполный список нельзя выдавать за эталон.
// У Gitea ответ такой же (плюс "page" и "total_count"), но "truncated":true значит другое: дерево
// отдаётся страницами по 1000 записей, и это не последняя — следующую просят тем же запросом с
// &page=N. У GitHub "truncated":true — дерево не поместилось в ответ, и страниц нет.
bool parseGitTree(const char* json, size_t length, GitTreeEntry* entries,
                  size_t capacity, size_t& count, bool& truncated);

// Отбор записей дерева: true — запись нужна. Дерево всего репозитория (тысячи
// записей) не помещается в таблицу, а нужна из него горстка путей.
using GitTreeFilter = bool (*)(void* context, const char* path,
                               bool directory);

// Папка для запроса дерева у Gitea (0.1.201; общая для обновления платы и WC Update — 0.1.202): пробел,
// '/' и всё, кроме букв, цифр и «-_.~», — как %XX. У Gitea «{коммит}:{папка}» — одна часть пути URL, и '/'
// внутри папки должен идти как %2F: с '/' как есть сервер отвечает 404 «page not found» (проверено на
// сервере 26.12.2026; GitHub принимал '/' как есть). false — результат не поместился в output.
bool encodeGitTreeDir(const char* path, char* output, size_t capacity);

// То же с отбором. Ненужные записи пропускаются, не занимая таблицы, и их
// пути и SHA не проверяются: странное имя в чужой части репозитория не
// должно ломать эталон. Синтаксис JSON проверяется весь, а отобранные
// записи — так же строго, как без отбора; отобранный путь длиннее
// GitTreeEntry::kPathSize — отказ целиком. filter == nullptr — как без отбора.
bool parseGitTree(const char* json, size_t length, GitTreeEntry* entries,
                  size_t capacity, size_t& count, bool& truncated,
                  GitTreeFilter filter, void* context);

}  // namespace zifi
