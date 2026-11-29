"""Пакет z80: run() у точек останова — как в z80 1.0b3, под который писались тесты.

z80 1.0b3 сообщал о точке останова, когда PC приходил на её адрес, а следующий run() с этого адреса
исполнял команду и шёл дальше. z80 1.2.0 (pio-venv с 01.10.2026) проверяет точку перед каждой командой,
и на старте run() тоже: повторный run() с того же адреса сразу возвращает ту же точку, не сделав ни
шага. Тесты, у которых обработчик точки PC не меняет (наблюдатель кадра _avi_draw у FTView, ЦАП
модели GS), так крутились вечно.

run(cpu) перешагивает точку методом step_over_breakpoint (одна команда без проверки точек) только если
прошлый run() доложил о ней и PC с тех пор тот же — то есть обработчик его не трогал. Иначе — обычный
run(): точка, на адрес которой срез тактов кончился без доклада, ловится следующим run(). Шаг ест такты
из ticks_to_stop; кончились на нём (или пришёл конец кадра) — run() не зовётся и возвращаются события
шага: ticks_to_stop 0 в 1.2.0 значит «без предела», и run() ушёл бы на целый кадр. На 1.0b3 метода
step_over_breakpoint нет, и run(cpu) — просто cpu.run().
"""
import z80

BREAKPOINT_HIT = getattr(z80.Z80Machine, '_BREAKPOINT_HIT', 1 << 1)   # 1.2.0 — 1, 1.0b3 — 2
TICKS_LIMIT_HIT = getattr(z80.Z80Machine, '_TICKS_LIMIT_HIT', 0)
END_OF_FRAME = getattr(z80.Z80Machine, '_END_OF_FRAME', 1)             # 1.2.0 — 8, 1.0b3 — 1
STEP = hasattr(z80.Z80Machine, 'step_over_breakpoint')


def run(cpu):
    """cpu.run() с перешагиванием точки, о которой доложил прошлый вызов (если PC не сдвинут)."""
    events = 0
    if STEP and getattr(cpu, '_compat_stopped_at', None) == cpu.pc:
        cpu._compat_stopped_at = None
        events = cpu.step_over_breakpoint()
        if events & (TICKS_LIMIT_HIT | END_OF_FRAME):
            return events & ~BREAKPOINT_HIT
    events |= cpu.run()
    if STEP:
        cpu._compat_stopped_at = cpu.pc if events & BREAKPOINT_HIT else None
    return events
