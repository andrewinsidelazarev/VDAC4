"""TGV.ELF (main/app.c) на ПК: DLL tests/tgv_dll.c с моделью ЦАП, MP3 — ffmpeg (libmp3lame).

Python играет роль плагина (FTVIEW4, банк TGV): TOPEN, TDATA порциями (все сразу или по просьбе WANT, как по ходу ролика),
TCTL «играть»/«пауза»/«дальше»/«стоп». Проверяется: до «играть» ЦАП на паузе, а начало звука уже в
его очереди (READY) — по «играть» звук начинается сразу; писки в MP3 звучат в свои моменты (содержимое
декодировано верно), длина сыгранного — длина звука; WANT просит ровно столько, сколько помещается;
звук, долитый по просьбам, играет без обрывов; пауза держит ЦАП; стоп и новый ролик.
"""
from __future__ import annotations

import time
import unittest

import tgv_host as th

RATE = 32000
BEEPS = [0.5, 1.5, 2.5]


@unittest.skipIf(th.missing() or not th.FFMPEG.exists(), th.missing() or 'нет ffmpeg')
class TgvAppTest(unittest.TestCase):
    mp3: bytes

    @classmethod
    def setUpClass(cls) -> None:
        cls.mp3 = th.encode_mp3(th.beeps_pcm(3.0, RATE, BEEPS), RATE, th.BUILD / 'audio')

    def setUp(self) -> None:
        self.app = th.TgvApp()

    def tearDown(self) -> None:
        self.app.stop()

    def open(self, size: int) -> None:
        code, reply = self.app.command(th.CMD_OPEN, size.to_bytes(4, 'little'))
        self.assertEqual((code, reply), (th.RESP_OPEN, b'\0'))

    def feed(self, data: bytes) -> dict:
        st = None
        for i in range(0, len(data), 1024):
            code, reply = self.app.command(th.CMD_DATA, data[i:i + 1024])
            self.assertEqual(code, th.RESP_STAT)
            st = self.app.status(reply)
        return st

    def ctl(self, op: int) -> dict:
        code, reply = self.app.command(th.CMD_CTL, bytes([op]))
        self.assertEqual(code, th.RESP_STAT)
        return self.app.status(reply)

    def stat(self) -> dict:
        return self.app.status(self.app.command(th.CMD_STAT)[1])

    def wait(self, cond, timeout: float = 5.0) -> dict:
        t0 = time.time()
        while time.time() - t0 < timeout:
            st = self.stat()
            if cond(st):
                return st
            time.sleep(0.005)
        self.fail(f'не дождались: {self.stat()}')

    def test_prefill_then_instant_start_and_correct_content(self) -> None:
        self.open(len(self.mp3))
        st = self.feed(self.mp3)
        self.assertEqual(st['received'], len(self.mp3))
        self.assertFalse(st['flags'] & th.ST_WANT, 'всё принято — больше не просит')
        self.wait(lambda s: s['flags'] & th.ST_READY)
        s = self.app.stats()
        self.assertEqual((s['played'], s['paused'], s['rate']), (0, 1, RATE), 'до «играть» ЦАП молчит')
        self.assertGreater(s['written'], 0, 'начало уже в очереди ЦАП')
        t_play = time.time()
        self.ctl(th.CTL_PLAY)
        self.wait(lambda s: s['flags'] & th.ST_DONE, timeout=8)
        while self.app.stats()['played'] < self.app.stats()['written']:
            time.sleep(0.01)
        s = self.app.stats()
        self.assertLess(s['first_ms'], 15, 'звук — сразу по «играть»')
        self.assertEqual(s['underruns'], 0)
        played = s['played'] / RATE
        self.assertAlmostEqual(played, 3.0, delta=0.1)
        self.assertGreaterEqual(time.time() - t_play, 2.8, 'играет в реальном времени')
        got = th.onsets(self.app.samples(), int(s['channels']), RATE)
        self.assertEqual(len(got), len(BEEPS), got)
        # Задержка кодека (LAME 576 + декодер 529 отсчётов ≈ 35 мс при 32 кГц) — у всех писков одна
        delays = [g - b for g, b in zip(got, BEEPS)]
        self.assertLess(max(delays) - min(delays), 0.002, delays)
        self.assertLess(abs(delays[0]), 0.06, delays)

    def test_streaming_by_want_plays_without_gaps(self) -> None:
        long_mp3 = th.encode_mp3(th.beeps_pcm(6.0, RATE, [1.0, 3.0, 5.0]), RATE, th.BUILD / 'audio6')
        self.open(len(long_mp3))
        pos = 0
        st = self.feed(long_mp3[:8192])                 # начало — как плагин перед роликом
        pos = 8192
        self.wait(lambda s: s['flags'] & th.ST_READY)
        self.ctl(th.CTL_PLAY)
        # Дальше — как плагин по ходу ролика: раз в кадр (82 мс) 2 КиБ, если просят
        while pos < len(long_mp3):
            st = self.stat()
            if st['flags'] & th.ST_WANT:
                self.assertGreaterEqual(st['free'], 2048)
                st = self.feed(long_mp3[pos:pos + 2048])
                pos += min(2048, len(long_mp3) - pos)
            time.sleep(0.082)
        self.wait(lambda s: s['flags'] & th.ST_DONE, timeout=10)
        time.sleep(0.2)
        s = self.app.stats()
        self.assertEqual(s['underruns'], 0)
        self.assertEqual(st['starves'], 0)
        self.assertAlmostEqual(s['played'] / RATE, 6.0, delta=0.15)

    def test_want_stops_at_fill_limit_and_returns_as_sound_plays(self) -> None:
        # 10 с MP3 (80 КБ) больше предела кольца WANT_FILL (48 КиБ): ESP просит, пока в кольце
        # меньше 48 КиБ, хотя места в нём ещё много, — плагин не льёт весь звук сразу и не
        # отнимает время у кадров. Звук играет — кольцо пустеет — ESP просит снова.
        long_mp3 = th.encode_mp3(th.beeps_pcm(10.0, RATE, [1.0]), RATE, th.BUILD / 'audio10')
        self.assertGreater(len(long_mp3), 72 * 1024)
        self.open(len(long_mp3))
        pos, st = 0, self.stat()
        while st['flags'] & th.ST_WANT:
            st = self.feed(long_mp3[pos:pos + 1024])
            pos += 1024
        self.assertGreaterEqual(pos, 48 * 1024)
        self.assertLessEqual(pos, 54 * 1024, 'до предела, а не до конца кольца')
        self.assertGreater(st['free'], 128 * 1024, 'место в кольце есть — не просит из-за предела')
        self.wait(lambda s: s['flags'] & th.ST_READY)
        self.ctl(th.CTL_PLAY)
        self.wait(lambda s: s['flags'] & th.ST_WANT, timeout=3)

    def test_pause_holds_and_resume_continues(self) -> None:
        self.open(len(self.mp3))
        self.feed(self.mp3)
        self.wait(lambda s: s['flags'] & th.ST_READY)
        self.ctl(th.CTL_PLAY)
        time.sleep(0.6)
        self.ctl(th.CTL_PAUSE)
        a = self.app.stats()['played']
        time.sleep(0.5)
        b = self.app.stats()['played']
        self.assertLess(b - a, RATE * 0.03, 'на паузе ЦАП стоит')
        self.ctl(th.CTL_RESUME)
        self.wait(lambda s: s['flags'] & th.ST_DONE, timeout=8)

    def test_volume_steps_and_limits(self) -> None:
        """TCTL 5/6 (TGV.ELF 1.1) — громкость ЦАП ESP шагом 16 в пределах 0…255; она — в ответе #F5."""
        app = self.app
        code, reply = app.command(th.CMD_STAT)
        self.assertEqual((code, len(reply)), (th.RESP_STAT, 16))
        start = app.status(reply)['volume']
        for _ in range(20):
            code, reply = app.command(th.CMD_CTL, bytes([6]))
        self.assertEqual(app.status(reply)['volume'], 0)
        code, reply = app.command(th.CMD_CTL, bytes([5]))
        self.assertEqual(app.status(reply)['volume'], 16)
        for _ in range(20):
            code, reply = app.command(th.CMD_CTL, bytes([5]))
        self.assertEqual(app.status(reply)['volume'], 255)
        self.assertEqual(start, 255)

    def test_slot0_request_is_done_by_the_task_and_reported(self) -> None:
        """TCTL 7 (TGV.ELF 1.2): ответ — сразу, core_back зовёт задача, итог — флаг 32 (64 — не вышло)."""
        app = self.app
        before = app.dll.d_back_calls()
        code, reply = app.command(th.CMD_CTL, bytes([7]))
        self.assertEqual(code, th.RESP_STAT)
        flags = 0
        for _ in range(100):
            flags = app.status(app.command(th.CMD_STAT)[1])['flags']
            if flags & 0x60:
                break
            time.sleep(0.01)
        self.assertEqual(flags & 0x60, 0x20)
        self.assertEqual(app.dll.d_back_calls(), before + 1)
        app.dll.d_back_result(-1)
        try:
            app.command(th.CMD_CTL, bytes([7]))
            for _ in range(100):
                flags = app.status(app.command(th.CMD_STAT)[1])['flags']
                if flags & 0x60:
                    break
                time.sleep(0.01)
            self.assertEqual(flags & 0x60, 0x40)
        finally:
            app.dll.d_back_result(0)

    def test_stop_and_new_video(self) -> None:
        self.open(len(self.mp3))
        self.feed(self.mp3)
        self.wait(lambda s: s['flags'] & th.ST_READY)
        self.ctl(th.CTL_PLAY)
        time.sleep(0.3)
        self.ctl(th.CTL_STOP)
        time.sleep(0.1)
        self.assertEqual(self.app.stats()['open'], 0, 'стоп закрыл ЦАП')
        self.open(len(self.mp3))                        # новый ролик — с начала
        st = self.feed(self.mp3[:4096])
        self.assertEqual(st['received'], 4096)
        self.assertTrue(st['flags'] & th.ST_WANT)
        self.wait(lambda s: s['flags'] & th.ST_READY)


if __name__ == '__main__':
    unittest.main()
