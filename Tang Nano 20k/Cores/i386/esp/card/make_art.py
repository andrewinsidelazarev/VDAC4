"""ПК 386. Пиксельная графика для VDAC4 в палитре cores_ui/tools/generate_art.py."""
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent
COLORS = [
    '#000000', '#090f1d', '#172332', '#293a4b', '#405365', '#698294',
    '#a4b3ba', '#d3dbd8', '#f0ede1', '#c0bba8', '#8b8d80', '#ece2c5',
    '#d8ccb0', '#aaa28e', '#616c6e', '#e46b58', '#ffa76e', '#f2cd70',
    '#79c48d', '#63d4c4', '#559cc6', '#8d92c8', '#c9a2ef', '#344856',
]


def podium():
    im = Image.new('P', (256, 128))
    im.putpalette([v for s in COLORS for v in bytes.fromhex(s[1:])])
    d = ImageDraw.Draw(im)
    d.polygon([(18, 105), (210, 95), (250, 110), (54, 124)], fill=1)
    d.line([(34, 119), (207, 110)], fill=3)
    return im


def place(dst, src, x, y, *, pitch, phase):
    # Сдвигаем целые столбцы. Ступени наклона обходят цифры и строки VGA.
    mask = src.point(lambda i: 255 if i else 0, 'L')
    for u in range(src.width):
        strip = (u, 0, u + 1, src.height)
        dst.paste(src.crop(strip), (x + u, y - (u + phase) // pitch), mask.crop(strip))


def panel(d, box, top, face, bottom):
    x, y, r, b = box
    d.rectangle(box, fill=face)
    d.line([(x, b - 1), (x, y), (r, y)], fill=top)
    d.line([(x + 1, b), (r, b), (r, y + 1)], fill=bottom)


def frequency(d, x, y):
    # Горят верхняя, средняя, нижняя и две правые секции обоих разрядов.
    for left in (x, x + 9):
        for v in (0, 5, 10):
            d.rectangle((left, y + v, left + 4, y + v + 1), fill=15)
            d.line((left + 1, y + v, left + 3, y + v), fill=16)
        for v in (1, 6):
            d.rectangle((left + 5, y + v, left + 6, y + v + 3), fill=15)
            d.line((left + 5, y + v + 1, left + 5, y + v + 2), fill=16)


def tower():
    im = Image.new('P', (82, 107))
    d = ImageDraw.Draw(im)
    # Крышка, боковая стенка и передняя кромка кожуха.
    d.polygon([(0, 91), (45, 91), (81, 105), (36, 105)], fill=1)
    for x in (40, 70):
        d.rectangle((x, 101, x + 7, 103), fill=14)
    d.polygon([(0, 0), (36, 13), (36, 101), (0, 88)], fill=13)
    d.line([(0, 87), (35, 100)], fill=10)
    d.polygon([(0, 0), (45, 0), (81, 13), (36, 13)], fill=11)
    d.line([(0, 0), (45, 0), (64, 7), (65, 8), (79, 13)], fill=8)
    d.point([(65, 7), (81, 13)], fill=0)
    d.line([(0, 0), (35, 13)], fill=9)
    d.line([(29, 98), (29, 11), (74, 11)], fill=10)
    d.line([(30, 98), (30, 12), (75, 12)], fill=12)
    d.rounded_rectangle((36, 13, 81, 101), radius=2, fill=12)
    d.line([(36, 99), (36, 15), (38, 13), (79, 13)], fill=8)
    d.line([(38, 101), (79, 101), (81, 99), (81, 15)], fill=13)
    # Два отсека, дисководы 5,25″ и 3,5″ в переходной рамке.
    panel(d, (39, 18, 78, 43), 10, 14, 11)
    panel(d, (40, 19, 77, 30), 11, 9, 13)
    d.rectangle((43, 23, 74, 24), fill=1)
    d.rectangle((55, 22, 62, 25), fill=1)
    d.rectangle((69, 21, 72, 28), fill=2)
    d.line([(69, 27), (69, 21), (71, 21)], fill=4)
    d.line((44, 27, 47, 27), fill=14)
    panel(d, (40, 32, 77, 42), 11, 12, 13)
    d.rectangle((45, 32, 72, 42), fill=10)
    d.rectangle((46, 33, 71, 41), fill=9)
    d.rectangle((48, 35, 69, 36), fill=2)
    d.line((48, 37, 69, 37), fill=11)
    d.rectangle((65, 38, 69, 40), fill=14)
    d.line((65, 38, 69, 38), fill=8)
    d.line((48, 39, 50, 39), fill=10)
    # Индикатор частоты, три светодиода, две кнопки и цилиндр замка.
    panel(d, (41, 48, 64, 65), 10, 1, 11)
    frequency(d, 45, 51)
    for y, c in ((50, 18), (55, 17), (60, 15)):
        d.rounded_rectangle((69, y, 75, y + 3), 1, fill=3)
        d.rectangle((70, y + 1, 74, y + 2), fill=c)
        d.line((71, y + 1, 72, y + 1), fill=8)
    for x in (43, 54):
        d.rectangle((x, 70, x + 7, 77), fill=14)
        panel(d, (x + 1, 70, x + 6, 76), 8, 9, 10)
    d.ellipse((67, 68, 76, 78), fill=11)
    d.ellipse((67, 68, 76, 77), fill=14)
    d.ellipse((68, 69, 75, 76), fill=6)
    d.rectangle((71, 70, 72, 75), fill=2)
    for y in range(83, 98, 3):
        d.line((42, y, 75, y), fill=14)
        d.line((42, y + 1, 75, y + 1), fill=11)
    return im


def navigator(d, x, y):
    # Стекло и две панели файлового менеджера. Имена и размеры — штрихи.
    d.rounded_rectangle((x, y, x + 65, y + 43), 7, fill=1)
    d.rounded_rectangle((x + 2, y + 2, x + 63, y + 41), 6, fill=2)
    for i, lengths in enumerate(((10, 7, 11, 6, 9), (7, 10, 9, 6, 10))):
        u, v = x + 5 + i * 29, y + 6
        d.rectangle((u, v, u + 26, v + 25), fill=3, outline=19)
        d.rectangle((u + 2, v + 2, u + 24, v + 20), fill=20)
        d.line((u + 8, v, u + 13, v), fill=7)
        for j, width in enumerate(lengths):
            r = v + 4 + j * 4
            c = 8 if j < 3 else 7
            if (i, j) == (0, 1):
                d.rectangle((u + 1, r - 1, u + 25, r + 1), fill=17)
                c = 2
            d.line((u + 3, r, u + 2 + width, r), fill=c)
            d.line((u + 19, r, u + 22, r), fill=c)
        d.line((u, v + 22, u + 26, v + 22), fill=19)
        d.line((u + 8, v + 23, u + 13, v + 23), fill=20)
    for i, color in enumerate((19, 20, 19, 17, 19, 20, 19, 17)):
        u = x + 6 + 14 * (i // 2) + 6 * (i % 2)
        d.rectangle((u, y + 34, u + 4, y + 36), fill=color)
    d.line([(x + 2, y + 16), (x + 2, y + 7), (x + 7, y + 2), (x + 20, y + 2)], fill=4)


def monitor():
    im = Image.new('P', (116, 79))
    d = ImageDraw.Draw(im)
    # Овальная опора и поворотная шейка под тяжёлым кинескопом.
    d.ellipse((29, 68, 107, 78), fill=1)
    d.ellipse((41, 67, 99, 76), fill=13)
    d.ellipse((41, 64, 99, 74), fill=9)
    d.ellipse((41, 62, 99, 73), fill=11)
    d.ellipse((45, 62, 97, 72), fill=10)
    d.rounded_rectangle((52, 58, 89, 71), 5, fill=14)
    d.rounded_rectangle((59, 58, 88, 71), 5, fill=13)
    d.line((53, 68, 88, 68), fill=10)
    # Сужение к тыльной части, плавное расширение у лицевой панели.
    d.polygon([(0, 20), (3, 16), (16, 13), (24, 10), (32, 9), (39, 65),
               (27, 62), (22, 60), (11, 52), (2, 48), (0, 44)], fill=13)
    d.polygon([(0, 20), (3, 16), (13, 14), (22, 10), (32, 8), (87, 5),
               (110, 8), (35, 12), (24, 12), (19, 14), (10, 19)], fill=11)
    d.line([(3, 16), (13, 14), (22, 10), (32, 8), (87, 5), (110, 8)], fill=8)
    d.polygon([(1, 20), (10, 19), (20, 13), (24, 12), (11, 21)], fill=9)
    for x in range(10, 25, 3):
        v = 23 - (x - 10) // 2
        d.line((x, v, x, v + 12), fill=10)
    d.polygon([(27, 24), (31, 10), (40, 10), (40, 61), (29, 61)], fill=13)
    d.line([(26, 61), (26, 14), (31, 9), (102, 7)], fill=10)
    d.line([(27, 61), (27, 14), (32, 9), (103, 8)], fill=12)
    d.rounded_rectangle((33, 8, 115, 67), radius=5, fill=12)
    d.line([(33, 61), (33, 12), (37, 8), (110, 8), (114, 11)], fill=8)
    d.line([(36, 66), (38, 67), (110, 67), (115, 62), (115, 12)], fill=13)
    d.rounded_rectangle((39, 12, 109, 59), radius=9, fill=8)
    d.rounded_rectangle((39, 12, 108, 58), radius=9, fill=10)
    d.rounded_rectangle((40, 13, 107, 57), radius=8, fill=14)
    navigator(d, 41, 14)
    d.line((35, 60, 113, 60), fill=13)
    d.line((37, 61, 112, 61), fill=11)
    for x in (78, 87):
        d.rectangle((x, 62, x + 5, 65), fill=14)
        d.line((x + 1, 62, x + 4, 62), fill=9)
    d.line((98, 64, 100, 64), fill=18)
    panel(d, (103, 62, 109, 65), 8, 9, 10)
    return im


def keyboard():
    # Группы 101-клавишной раскладки AT. Один шаг клавиши — шесть пикселей.
    deck = Image.new('P', (145, 22), 11)
    d = ImageDraw.Draw(deck)
    d.line((0, 0, 144, 0), fill=8)

    def key(x, y, w=6, gray=False, h=3):
        d.rectangle((x, y, x + w - 1, y + h - 1), fill=10)
        d.rectangle((x, y, x + w - 2, y + h - 2), fill=9 if gray else 8)
        d.line((x + 1, y + h - 1, x + w - 2, y + h - 1), fill=10 if gray else 13)

    key(4, 1, gray=True)
    for start in (14, 42, 70):
        for i in range(4):
            key(start + i * 6, 1, gray=True)
    rows = ((0, 13, 12), (9, 12, 9), (10, 11, 14), (13, 10, 17))
    for row, (left, middle, right) in enumerate(rows):
        y = 6 + 3 * row
        if left:
            key(4, y, left, True)
        for i in range(middle):
            key(4 + left + 6 * i, y)
        key(94 - right, y, right, True)
    for x in (4, 14, 76, 86):
        key(x, 18, 8, True)
    key(26, 18, 46)
    for x in (98, 104, 110):
        for y in (1, 6, 9, 18):
            key(x, y, gray=True)
    key(104, 15, gray=True)
    for row in range(4):
        for col in range(3):
            key(119 + 6 * col, 6 + 3 * row, gray=row == 0)
    key(119, 18, 12)
    key(131, 18)
    key(137, 6, gray=True)
    for y in (9, 15):
        key(137, y, gray=True, h=6)

    im = Image.new('P', (164, 26))
    d = ImageDraw.Draw(im)
    d.polygon([(0, 3), (144, 3), (163, 25), (18, 25)], fill=1)
    d.polygon([(0, 0), (18, 21), (18, 24), (0, 3)], fill=13)
    d.rectangle((18, 21, 162, 24), fill=9)
    d.line((18, 24, 162, 24), fill=13)
    for y in range(deck.height):
        im.paste(deck.crop((0, y, 145, y + 1)), (y * 6 // 7, y))
    d.line((18, 21, 162, 21), fill=8)
    return im


def icon():
    # Собственная сетка значка сохраняет обе панели и сегменты при ширине 56.
    im = podium().resize((56, 28), Image.Resampling.NEAREST)
    d = ImageDraw.Draw(im)
    d.polygon([(34, 1), (44, 1), (51, 3), (42, 4)], fill=11)
    d.polygon([(34, 1), (42, 4), (42, 22), (34, 19)], fill=13)
    d.line((40, 4, 40, 21), fill=10)
    d.rectangle((42, 4, 51, 22), fill=12)
    d.line((42, 4, 51, 3), fill=8)
    d.line((42, 22, 51, 22), fill=13)
    d.rectangle((43, 5, 50, 9), fill=9)
    d.line((43, 6, 50, 6), fill=1)
    d.line((49, 5, 49, 7), fill=2)
    d.line((44, 8, 48, 8), fill=3)
    d.rectangle((42, 10, 50, 16), fill=1)
    for x in (43, 47):
        for y in (11, 13, 15):
            d.line((x, y, x + 2, y), fill=15)
        d.line((x + 2, 11, x + 2, 15), fill=15)
    for x in (43, 46, 49):
        d.line((x, 17, x + 1, 17), fill=14)
    for y in (19, 21):
        d.line((43, y, 50, y), fill=10)

    d.ellipse((15, 17, 29, 20), fill=9)
    d.line((17, 19, 26, 19), fill=13)
    d.polygon([(7, 9), (14, 6), (14, 18), (7, 14)], fill=13)
    d.polygon([(7, 9), (12, 6), (26, 5), (31, 5), (15, 7)], fill=11)
    d.rounded_rectangle((14, 5, 32, 18), 1, fill=12)
    d.line((14, 6, 31, 5), fill=8)
    d.rounded_rectangle((15, 6, 31, 16), 2, fill=2)
    for x in (16, 24):
        d.rectangle((x, 8, x + 6, 13), fill=20, outline=19)
        d.line((x + 1, 9, x + 4, 9), fill=7)
        d.line((x + 1, 11, x + 3, 11), fill=7)
    d.line((17, 11, 21, 11), fill=17)
    for x, c in ((17, 19), (20, 20), (23, 19), (26, 17), (29, 20)):
        d.line((x, 15, x + 1, 15), fill=c)
    d.point([(25, 17), (27, 17), (30, 17)], fill=14)

    d.polygon([(5, 22), (36, 21), (40, 25), (9, 26)], fill=11)
    for u in range(32):
        y = 22 - u // 20
        d.line((5 + u, y, 9 + u, y + 4), fill=11)
        d.point((9 + u, y + 5), fill=13)
        if u not in (0, 20, 25, 31):
            d.point((6 + u, y + 1), fill=13 if u % 2 else 8)
            d.point((7 + u, y + 2), fill=9)
            d.point((8 + u, y + 3), fill=8 if u % 2 or 5 < u < 15 else 13)
    return im


def main():
    # Слева вверху остаётся место под строку с годом и производителем.
    im = podium()
    place(im, tower(), 155, 5, pitch=25, phase=10)
    place(im, monitor(), 34, 20, pitch=14, phase=9)
    place(im, keyboard(), 22, 98, pitch=20, phase=5)
    for name, frame in (('image.png', im), ('icon.png', icon())):
        frame.info['transparency'] = 0
        frame.convert('RGBA').save(ROOT / name)


if __name__ == '__main__':
    main()
