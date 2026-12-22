"""Оригинальный пиксель-арт C64: хлебница и однокнопочный джойстик.

Только геометрические примитивы Pillow; без надписей, эмблем и чужих рисунков.
Палитра и подиум из cores_ui/tools/generate_art.py. Alpha строго 0/255.
Запуск: python -B make_art.py. Пишет image.png и icon.png рядом со сценарием.
"""
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent
COLORS = [
    '#000000', '#090f1d', '#172332', '#293a4b', '#405365', '#698294',
    '#a4b3ba', '#d3dbd8', '#f0ede1', '#c0bba8', '#8b8d80', '#ece2c5',
    '#d8ccb0', '#aaa28e', '#616c6e', '#e46b58', '#ffa76e', '#f2cd70',
    '#79c48d', '#63d4c4', '#559cc6', '#8d92c8', '#c9a2ef', '#344856',
]


def machine():
    im = Image.new('P', (256, 128), 0)
    im.putpalette([c for s in COLORS for c in bytes.fromhex(s[1:])]
                  + [0] * (768 - len(COLORS) * 3))
    d = ImageDraw.Draw(im)

    # Общая тень, подиум и нижний блик всех карточек.
    d.polygon([(18, 105), (210, 95), (250, 110), (54, 124)], fill=1)
    d.line([(34, 119), (207, 110)], fill=3)

    # Тот же ракурс: передняя кромка поднимается вправо, виден левый бок.
    def p(u, v, down=0):
        return round(49 + u + .38 * v), round(29 - .082 * u + .69 * v + down)

    def surface(points, color):
        d.polygon([p(u, v) for u, v in points], fill=color)

    def stroke(points, color, width=1):
        d.line([p(u, v) for u, v in points], fill=color, width=width)

    outline = [(7, 0), (149, 0), (157, 7), (157, 68),
               (151, 76), (7, 76), (0, 69), (0, 8)]

    # Толстая хлебница: закруглённые фаски, высокий задник, тоньше спереди.
    def depth(v):
        return round(21 - v * .11)

    d.polygon([p(u, v, depth(v) + 3) for u, v in outline], fill=1)
    for a, b, color in (((0, 8), (0, 69), 13), ((0, 69), (7, 76), 13),
                        ((7, 76), (151, 76), 9), ((151, 76), (157, 68), 10),
                        ((157, 68), (157, 7), 10)):
        d.polygon([p(*a), p(*b), p(*b, depth(b[1])), p(*a, depth(a[1]))], fill=color)
    surface(outline, 12)
    stroke(outline + [outline[0]], 13)
    stroke([(0, 8), (7, 0), (149, 0), (157, 7)], 11)
    stroke([(0, 69), (7, 76), (151, 76), (157, 68)], 11)
    d.line([p(7, 76, 9), p(151, 76, 9), p(157, 68, 10)], fill=13)
    d.line([p(0, 15, 5), p(0, 64, 5)], fill=9)

    # Умеренно широкая задняя полка; только вентиляция, никаких эмблем.
    for u in range(13, 124, 6):
        stroke([(u, 5), (u + 2, 12)], 13)
    surface([(137, 10), (143, 10), (143, 14), (137, 14)], 10)
    surface([(138, 10), (142, 10), (142, 13), (138, 13)], 15)
    stroke([(138, 10), (141, 10)], 16)

    # Утопленная клавиатура. Тёмные лицевые грани, тёплые приглушённые верхи.
    surface([(9, 19), (128, 19), (128, 69), (9, 69)], 13)
    surface([(11, 20), (127, 20), (127, 67), (11, 67)], 1)

    def key(u, v, w=7, h=7, light=False):
        surface([(u, v), (u + w, v), (u + w, v + h + 2), (u, v + h + 2)],
                13 if light else 1)
        surface([(u, v), (u + w, v), (u + w, v + h), (u, v + h)],
                9 if light else 1)
        if not light:
            # ?????? ????? ?? ?????? ????????, ??? ????? ?????? ? ????? ???????.
            stroke([(u + 1, v + 2), (u + w - 1, v + 2)], 13)
            stroke([(u + 1, v + 3), (u + w - 1, v + 3)], 10)
        stroke([(u, v + h), (u + w, v + h)], 12 if light else 14)
        stroke([(u, v), (u + w, v)], 11 if light else 13)

    for row in range(4):
        for col in range(13):
            key(13 + col * 8.5, 22 + row * 9, w=6.5)
    # Широкий пробел и нижние крайние клавиши.
    key(13, 58, 14, 6)
    key(30, 58, 73, 6)
    key(106, 58, 15, 6)

    # Ровно четыре отдельные светлые функциональные клавиши справа.
    surface([(133, 20), (150, 20), (150, 63), (133, 63)], 13)
    for row in range(4):
        key(135, 22 + row * 10, 12, 6, light=True)

    # Кабель и джойстик впереди слева, не закрывающий клавиатуру.
    d.line([p(0, 42, 12), (35, 65), (21, 70), (20, 83), (36, 91)], fill=1, width=4)
    d.line([p(0, 42, 12), (35, 65), (21, 70), (20, 83), (36, 91)], fill=4, width=2)
    base = [(24, 88), (57, 84), (77, 98), (76, 108),
            (43, 114), (23, 101)]
    d.polygon([(x, y + 4) for x, y in base], fill=1)
    d.line([(43, 118), (76, 112), (77, 103)], fill=3)
    d.polygon(base, fill=2)
    d.line(base + [base[0]], fill=4)
    d.line([(24, 88), (57, 84), (77, 98)], fill=5)
    d.line([(26, 99), (43, 110), (72, 105)], fill=3)

    # Чёрная рукоятка с манжетой и бликом на левой грани.
    d.ellipse((37, 89, 57, 99), fill=1)
    d.ellipse((40, 89, 54, 96), fill=4)
    d.polygon([(44, 73), (50, 72), (51, 94), (44, 95)], fill=1)
    d.line([(44, 75), (45, 92)], fill=5, width=2)
    d.polygon([(40, 64), (45, 61), (51, 62), (55, 67),
               (54, 76), (50, 80), (44, 79), (40, 73)], fill=1)
    d.line([(40, 71), (40, 65), (45, 62), (50, 63)], fill=5, width=2)
    d.line([(42, 73), (45, 76)], fill=3)

    # Одна красная кнопка огня с тёмным ободом.
    d.ellipse((59, 96, 72, 105), fill=1)
    d.ellipse((60, 95, 71, 102), fill=15)
    d.line([(62, 95), (67, 95)], fill=16)

    im.info['transparency'] = 0
    return im


def main():
    image = machine().convert('RGBA')
    image.save(ROOT / 'image.png')
    image.resize((56, 28), Image.Resampling.NEAREST).save(ROOT / 'icon.png')
    print('image.png: 256x128; icon.png: 56x28; alpha: 0/255')


if __name__ == '__main__':
    main()
