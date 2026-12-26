"""Ответ API GitHub по HTTP/1.1 кусками (0.1.199, include/zifi/http_chunks.hpp).

26.12.2026 VDAC4 Online Update писал «GitHub tree: bad answer (http 200)». Обновление спрашивало GitHub
по HTTP/1.0; свежий (не из кэша) ответ на такой запрос идёт без длины, до закрытия соединения, и GitHub
закрывал его раньше конца: дерево папки Network (95 426 байтов) четыре раза из четырёх пришло оборванным
на 62–74 КБ с кодом 200. На HTTP/1.1 тот же ответ приходит целиком, кусками. Теперь:
- NetWcFetcher спрашивает api.github.com по HTTP/1.1 (только его: остальным запрос прежний);
- NetClient разбирает тело кусками, а обрыв посреди кусков — отказ, не «конец тела»;
- ответ API 200, в котором JSON не дошёл до последней скобки, — отказ «answer cut short»;
- Vdac4Updater такой запрос повторяет (стенд host_vup, test_vdac4_update_host).
Стенд MSVC проверяет HttpChunks на любых кусках и любой нарезке потока; проверки по исходникам — что
загрузчик и NetClient устроены именно так.
"""
import subprocess
import unittest

from test_weather_parse import ROOT, build_exe

BUILD = ROOT / '.test-build' / 'http_chunks_host'


def text(*parts: str) -> str:
    return ROOT.joinpath(*parts).read_text(encoding='utf-8').replace('\r\n', '\n')


def body_of(source: str, head: str) -> str:
    start = source.index(head)
    return source[start:source.index('\n}\n', start)]


class HttpChunksTest(unittest.TestCase):
    def test_host(self) -> None:
        exe = build_exe(BUILD, 'http_chunks_host.exe', [ROOT / 'include'],
                        [(ROOT / 'tests' / 'http_chunks_host.cpp', 'host.obj')])
        if exe is None:
            self.skipTest('нет MSVC (vcvars64.bat)')
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=110)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.strip(), 'OK')

    def test_fetcher_asks_the_api_in_http11(self) -> None:
        body = body_of(text('src', 'wc_update_service.cpp'), 'bool NetWcFetcher::get(')
        self.assertIn('client_.setHttp11(api);', body)
        # до запроса, и только для API: файлы идут как прежде. API — это api.github.com (WC Update) и
        # пути /api/v1/ Git-сервера автора (0.1.201: обновление платы; у него API и файлы — один сервер)
        self.assertLess(body.index('const bool api = strcmp(host, "api.github.com") == 0 || '
                                   'strncmp(path, "/api/v1/", 8) == 0;'), body.index('client_.setHttp11(api);'))
        self.assertLess(body.index('client_.setHttp11(api);'), body.index('client_.httpGet('))
        self.assertEqual(body.count('setHttp11'), 1)

    def test_cut_api_answer_is_a_failure(self) -> None:
        body = body_of(text('src', 'wc_update_service.cpp'), 'bool NetWcFetcher::get(')
        check = ('if (api && status == 200 && !jsonEnd.done()) {\n    client_.close();\n'
                 '    snprintf(error, errorSize, "answer cut short");\n    return false;\n  }')
        self.assertIn(check, body)
        self.assertLess(body.index('if (!client_.idle()) {'), body.index(check))     # после чтения ответа

    def test_client_request_and_chunks(self) -> None:
        src = text('src', 'net_client.cpp')
        get = body_of(src, 'bool NetClient::httpGet(')
        self.assertIn('const char* const version = http11_ ? "1.1" : "1.0";', get)
        self.assertEqual(get.count(' HTTP/%s\\r\\n"'), 4)          # все четыре вида запроса
        self.assertNotIn('HTTP/1.0\\r\\n', get)
        # соединение — на один запрос, если не просили оставить его (0.1.200)
        self.assertEqual(get.count('"Connection: %s\\r\\n\\r\\n"'), 4)
        self.assertIn('const char* const connection = keepAlive_ && http11_ && useTls ? "keep-alive" : "close";', get)
        header = body_of(src, 'bool NetClient::readHttpHeader(')
        self.assertIn('if (!http11_) {\n      setError(error, errorSize, "chunked unsupported");\n      return false;\n    }', header)
        self.assertIn('chunked_ = true;\n    chunks_.reset();', header)
        receive = body_of(src, 'bool NetClient::receive(')
        self.assertIn('if (bodyActive_ && chunked_ && chunks_.done()) {\n    eof = true;', receive)
        self.assertIn('if (!chunks_.feed(output, received, body)) {', receive)
        self.assertIn('const bool cut = bodyActive_ && chunked_ && !chunks_.done();', receive)
        self.assertIn('setError(error, errorSize, "connection lost");\n      return false;', receive)
        # по умолчанию — HTTP/1.0: программам Z80 запрос не меняется
        self.assertIn('http11_(false),', src)
        self.assertIn('keepAlive_(false),', src)
        self.assertEqual(text('src', 'main.cpp').count('setHttp11'), 0)
        self.assertEqual(text('src', 'main.cpp').count('setKeepAlive'), 0)

    def test_api_requests_share_one_connection(self) -> None:
        """0.1.200: 11 запросов проверки к api.github.com — по одному соединению. На плате запрос стоил
        ~3,9 с, почти всё — новое защищённое соединение («GitHub list 42965 ms (11 requests)»)."""
        fetch = body_of(text('src', 'wc_update_service.cpp'), 'bool NetWcFetcher::get(')
        self.assertIn('client_.setKeepAlive(api);', fetch)
        self.assertLess(fetch.index('client_.setKeepAlive(api);'), fetch.index('client_.httpGet('))
        # за JSON тело дочитывается до конца: иначе следующий запрос по этому соединению не послать
        self.assertIn('if (!client_.bodyFramed()) {\n          break;', fetch)
        self.assertIn('tail = true;', fetch)
        self.assertIn('if (!client_.idle()) {\n    client_.close();', fetch)
        src = text('src', 'net_client.cpp')
        get = body_of(src, 'bool NetClient::httpGet(')
        # старое соединение — только к тому же серверу и порту и только открытое
        self.assertIn('port == alivePort_ && host != nullptr && strcmp(host, httpHost_) == 0', get)
        self.assertLess(get.index('strcmp(host, httpHost_) == 0'), get.index('snprintf(httpHost_'))
        self.assertIn('if (!reuse && !(useTls ? openTls(', get)
        # сервер закрыл простаивавшее соединение — тот же запрос по новому, один раз
        self.assertIn('if (reuse) {', get)
        self.assertIn('reuse = false;\n        continue;', get)
        self.assertIn('reusable_ = keepAlive_ && http11_ && useTls && !serverCloses_ &&', get)
        finish = body_of(src, 'void NetClient::finishBody(')
        self.assertIn('if (!reusable_ || transport_ == nullptr) {\n    close();\n    return;', finish)
        self.assertIn('idle_ = true;', finish)
        # когда запросы кончились, соединение закрывается: память TLS нужна остальной проверке
        self.assertIn('fetcher_.release();', body_of(text('src', 'vdac4_updater.cpp'), 'bool Vdac4Updater::check('))
        self.assertIn('fetcher_.release();', body_of(text('src', 'wc_updater.cpp'), 'bool WcUpdater::fetchRemote('))
        self.assertIn('void release() override { client_.close(); }', text('include', 'zifi', 'wc_update_service.hpp'))


if __name__ == '__main__':
    unittest.main()
