// Проверка hdmi_720p: 1) 60 Гц — побитно исходный модуль с кодом 4; 2) 50 Гц — побитно исходный с кодом 19;
// 3) переключение на ходу — только на границе кадра, каждый кадр целый: 750 строк, импульсы по 40 пикселей.
#include "Vhdmi_720p_test.h"
#include "verilated.h"
#include <cstdio>
#include <cstdlib>
int main() {
    VerilatedContext ctx; Vhdmi_720p_test q{&ctx};
    unsigned long long t = 0, bad60 = 0, bad50 = 0; unsigned seed = 1, errors = 0;
    unsigned clocks = 0, hs = 0, hswide = 0, vs = 0, frames = 0, oldhs = 0, f50 = 0, f60 = 0, mode = 0, vic = 0;
    q.live_fifty = 0;
    while (frames < 7) {
        if (t % 100 == 0) { seed = seed * 1103515245u + 12345u; q.rgb = seed >> 8; q.sample = seed >> 16; }
        q.clk_audio = (t / 773) & 1;                       // 74,25 МГц / 48 кГц / 2
        if (t == 700000) q.live_fifty = 1;                 // посреди кадра
        if (t == 5200000) q.live_fifty = 0;
        q.clk_pixel = 0; ctx.time(2 * t); q.eval();
        if (!q.same60) bad60++;
        if (!q.same50) bad50++;
        if (q.live_cx == 0 && q.live_cy == 0 && t) {       // кадр кончился: подвести итог
            const unsigned want = mode ? 1980 : 1650;
            const bool ok = clocks == want * 750 && hs == 750 && hswide == 750 * 40 && vs == 5 * want && vic == (mode ? 19u : 4u);
            printf("кадр %u: %s, тактов %u, строк %u, импульс строки %u, кадра %u тактов, код режима %u — %s\n", frames,
                   mode ? "50 Гц" : "60 Гц", clocks, hs, hswide / 750, vs, vic, ok ? "верно" : "ОШИБКА");
            errors += !ok; (mode ? f50 : f60)++; frames++; clocks = hs = hswide = vs = 0;
        }
        if (q.live_cx == 0 && q.live_cy == 0) { mode = q.live_50; vic = q.live_vic; }
        else if (mode != q.live_50) { errors++; mode = q.live_50; printf("ОШИБКА: режим сменился посреди кадра\n"); }
        clocks++; hs += q.live_hs && !oldhs; hswide += q.live_hs; vs += q.live_vs; oldhs = q.live_hs;
        q.clk_pixel = 1; ctx.time(2 * t + 1); q.eval(); t++;
    }
    printf("тактов %llu; расхождений 60 Гц: %llu, 50 Гц: %llu; кадров 60/50 Гц: %u/%u\n", t, bad60, bad50, f60, f50);
    const bool ok = !bad60 && !bad50 && !errors && f50 >= 2 && f60 >= 2;
    puts(ok ? "ВСЁ ВЕРНО" : "ЕСТЬ ОШИБКИ"); fflush(stdout); _Exit(!ok);
}
