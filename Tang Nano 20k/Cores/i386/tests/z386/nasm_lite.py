#!/usr/bin/env python3
# Маленький переводчик с языка NASM на язык ассемблера clang (23.12.2026).
#
# ЗАЧЕМ. У автора процессора z386 есть 94 проверки защищённого режима. Написаны они для ассемблера NASM, а у нас в
# сборке уже есть clang. Ставить ради этого ещё один ассемблер незачем: из NASM там используется малая часть.
#
# КАК РАБОТАЕТ. Макросы раскрываются, метки и постоянные (equ) заменяются числами, строки переводятся по одной, готовый
# текст собирают clang и ld.lld. Адреса меток заранее неизвестны, поэтому сборка повторяется: адреса прошлого прохода
# идут в следующий, пока не перестанут меняться (обычно три-четыре прохода). Команды, которые языки понимают по-разному
# (IRET, RETF, PUSH числа, дальние переходы), пишутся готовыми байтами.
#
# Запуск отдельно: python nasm_lite.py ФАЙЛ.asm ВЫХОД.bin [ПАПКА_ДЛЯ_ВРЕМЕННЫХ]
import re
import subprocess
import sys
from pathlib import Path

LLVM = Path(r'E:\zx\llvm\bin')
SIZES = {'byte', 'word', 'dword', 'qword', 'tword', 'fword'}
REGS = set('''al ah ax eax bl bh bx ebx cl ch cx ecx dl dh dx edx si esi di edi bp ebp sp esp cs ds es fs gs ss
cr0 cr2 cr3 cr4 dr0 dr1 dr2 dr3 dr6 dr7 tr6 tr7 st st0 st1 st2 st3 st4 st5 st6 st7'''.split())
SREGS = ['es', 'cs', 'ss', 'ds', 'fs', 'gs']
WORDS = ['ax', 'cx', 'dx', 'bx', 'sp', 'bp', 'si', 'di']
DWORDS = ['e' + w for w in WORDS]
JUMPS = re.compile(r'^(j\w+|call|loop\w*)$')
PREFIX = {'rep', 'repe', 'repz', 'repne', 'repnz', 'lock'}


def strip_comment(line):
    out, q = '', ''
    for ch in line:
        if q:
            q = '' if ch == q else q
        elif ch in '\'"`':
            q = ch
        elif ch == ';':
            break
        out += ch
    return out.rstrip()


def split_args(text):
    """Разделить по запятым верхнего уровня; {…} — один довод целиком."""
    out, cur, depth, q = [], '', 0, ''
    for ch in text:
        if q:
            q = '' if ch == q else q
        elif ch in '\'"':
            q = ch
        elif ch in '{[(':
            depth += 1
        elif ch in '}])':
            depth -= 1
        if ch == ',' and not depth and not q:
            out.append(cur.strip())
            cur = ''
        else:
            cur += ch
    if cur.strip() or out:
        out.append(cur.strip())
    return [a[1:-1] if a.startswith('{') and a.endswith('}') else a for a in out]


def number(tok):
    t = tok.lower().replace('_', '')
    if re.fullmatch(r'0x[0-9a-f]+', t):
        return int(t, 16)
    if re.fullmatch(r'[0-9][0-9a-f]*h', t):
        return int(t[:-1], 16)
    if re.fullmatch(r'[01]+b', t):
        return int(t[:-1], 2)
    if re.fullmatch(r'[0-9]+d?', t):
        return int(t.rstrip('d'))
    return None


TOKEN = re.compile(r"'[^']*'|\"[^\"]*\"|\$\$|\$|\.\.@\w+|\.?[A-Za-z_@?%][\w.@?$#~]*|[0-9]\w*|<<|>>|//|\S|\s+")


class Program:
    def __init__(self, path):
        self.count = 0
        self.defines = {}
        self.macros = {}
        self.lines = self.expand(path.read_text(encoding='utf-8', errors='replace').splitlines())
        self.labels = {}

    # ---- макросы, повторы, постоянные препроцессора
    def expand(self, lines):
        out, i = [], 0
        while i < len(lines):
            line = strip_comment(lines[i])
            i += 1
            word = line.split()
            if not word:
                continue
            key = word[0].lower()
            if key in ('%macro', '%rep'):
                body, depth, end = [], 1, '%endmacro' if key == '%macro' else '%endrep'
                while True:
                    text = strip_comment(lines[i])
                    i += 1
                    first = text.split()[0].lower() if text.split() else ''
                    depth += (first == key) - (first == end)
                    if not depth:
                        break
                    body.append(text)
                if key == '%macro':
                    self.macros[word[1]] = body
                else:
                    for _ in range(self.constant(' '.join(word[1:]))):
                        out += self.expand(body)
                continue
            if key in ('%assign', '%define'):
                value = ' '.join(word[2:])
                self.defines[word[1]] = str(self.constant(value)) if key == '%assign' else value
                continue
            if key.startswith('%') and not key.startswith('%%'):
                raise SystemExit(f'nasm_lite: не умею {line}')
            line = re.sub(r'\s*%\+\s*', '', re.sub(r'%\+\s*(\w+)', lambda m: '%+' + self.defines.get(m[1], m[1]), line))
            line = self.define(line)
            m = re.match(r'\s*((?:[\w.$@?]+:)?)\s*(\w+)\s*(.*)$', line)
            if m and m[2] in self.macros:
                if m[1]:
                    out.append(m[1])
                args = split_args(m[3])
                self.count += 1
                body = []
                for text in self.macros[m[2]]:
                    text = text.replace('%%', f'..@{self.count}_')
                    for n in range(len(args), 0, -1):
                        text = text.replace(f'%{n}', args[n - 1])
                    body.append(text)
                out += self.expand(body)
                continue
            out.append(line)
        return out

    def define(self, line):
        if not self.defines:
            return line
        return ''.join(self.defines.get(t, t) for t in TOKEN.findall(line))

    def constant(self, text):
        return int(eval(self.python(self.define(text), {}, 0, 0), {}))

    # ---- выражения
    def python(self, text, names, here, base):
        out = ''
        for t in TOKEN.findall(text):
            n = number(t) if t[0].isdigit() else None
            if n is not None:
                out += str(n)
            elif t == '$':
                out += str(here)
            elif t == '$$':
                out += str(base)
            elif t[0] in '\'"' and len(t) > 1:
                out += str(int.from_bytes(t[1:-1].encode('latin-1'), 'little'))
            elif t == '/':
                out += '//'
            elif re.match(r'(\.\.@|\.?[A-Za-z_@?])', t):
                out += str(names(t))
            else:
                out += t
        return out

    def value(self, text, here):
        return int(eval(self.python(text, self.name, here, self.org), {}))

    def full(self, name):
        if '..@' in name or name.startswith('.@'):
            return '..@' + name.split('@', 1)[1]
        return self.scope + name if name.startswith('.') else name

    def name(self, t):
        f = self.full(t)
        if f in self.equ:
            return self.equ[f]
        self.used.add(f)
        return self.labels.get(f, 0x1000)

    # ---- один проход
    def listing(self):
        self.scope, self.equ, self.used, self.org, self.bits = '', {}, set(), 0, 16
        names, out = {}, ['.intel_syntax noprefix', '.text', '.code16', '__start:']
        # постоянные могут стоять ниже своего первого употребления
        for _ in range(3):
            scope = ''
            for n, line in enumerate(self.lines):
                m = re.match(r'\s*([\w.@?$]+?):?\s+equ\s+(.*)$', line, re.I)
                lab = re.match(r'\s*([A-Za-z_?][\w@?$]*):', line)
                if m:
                    self.scope = scope
                    here = self.labels.get(f'@{n}', 0)
                    try:
                        self.equ[self.full(m[1])] = self.value(m[2], here)
                    except NameError:
                        pass
                elif lab:
                    scope = lab[1]
                m = re.match(r'\s*\[?org\s+([^\]]+)', line, re.I)
                if m:
                    self.org = self.value(m[1], 0)
        self.scope = ''
        for n, line in enumerate(self.lines):
            here = self.labels.get(f'@{n}', self.org)
            text = line.strip()
            if re.match(r'[\w.@?$]+:?\s+equ\s', text, re.I):
                names[f'@{n}'] = f'L{n}'
                out.append(f'L{n}:')
                continue
            m = re.match(r'(\.\.@\w+|\.?[A-Za-z_?][\w.@?$]*):(.*)$', text)
            if not m:
                m = re.match(r'(\.\.@\w+|\.?[A-Za-z_?][\w.@?$]*)\s+((?:d[bwdq]|times|resb|resw|resd|resq)\b.*)$', text, re.I)
                if m and m[1].lower() in ('times',) or m and re.match(r'(?i)d[bwdq]$|res[bwdq]$', m[1]):
                    m = None
            if m and not re.match(r'(?i)(cs|ds|es|fs|gs|ss)$', m[1]):
                if not m[1].startswith('.'):
                    self.scope = m[1]
                f = self.full(m[1])
                names[f] = f'N{n}'
                out.append(f'N{n}:')
                text = m[2].strip()
            names[f'@{n}'] = f'L{n}'
            out.append(f'L{n}:')
            if text:
                out += self.statement(text, here)
        self.names = names
        return '\n'.join(out) + '\n'

    def data(self, op, rest, here):
        size = {'db': 1, 'dw': 2, 'dd': 4, 'dq': 8}[op]
        out = []
        for a in split_args(rest):
            if len(a) > 2 and a[0] in '\'"' and a[-1] == a[0]:
                raw = a[1:-1].encode('latin-1')
                raw += bytes(-len(raw) % size)
                out += [str(b) for b in raw] if size == 1 else [str(int.from_bytes(raw[k:k + size], 'little')) for k in range(0, len(raw), size)]
            else:
                out.append(str(self.value(a, here) & ((1 << 8 * size) - 1)))
        return ['.' + {1: 'byte', 2: 'short', 4: 'long', 8: 'quad'}[size] + ' ' + ', '.join(out)]

    def statement(self, text, here):
        word = text.split(None, 1)
        op, rest = word[0].lower(), word[1].strip() if len(word) > 1 else ''
        if text.startswith('['):
            op, rest = (text.strip('[] ').split(None, 1) + [''])[:2]
            op = op.lower()
        if op in ('bits', 'use16', 'use32'):
            self.bits = 32 if '32' in (op + rest) else 16
            return [f'.code{self.bits}']
        if op in ('org', 'section', 'segment', 'cpu', 'global', 'default'):
            return []
        if op in ('db', 'dw', 'dd', 'dq'):
            return self.data(op, rest, here)
        if op in ('resb', 'resw', 'resd', 'resq'):
            return [f'.skip {self.value(rest, here) * {"b": 1, "w": 2, "d": 4, "q": 8}[op[3]]}']
        if op == 'align':
            a = split_args(rest)
            fill = self.value(a[1].split()[-1], here) if len(a) > 1 else 0x90
            return [f'.balign {self.value(a[0], here)}, {fill}']
        if op == 'times':
            count, inner = self.times_split(rest)
            if '$' in count:                                    # «дополнить до адреса»
                at = re.match(r'(.*?)-\s*\(\s*\$\s*-\s*(\$\$|[\w.]+)\s*\)\s*$', count.strip().strip('()') if count.count('(') == 0 else count.strip())
                if at:
                    base = self.org if at[2] == '$$' else self.name(at[2])
                    fill = self.value(inner.split(None, 1)[1], here) if inner.lower().startswith('db') else 0x90
                    return [f'.org {self.value(at[1], here) + base - self.org}, {fill}']
            n = self.value(count, here)
            return ['.rept ' + str(max(n, 0)), *self.statement(inner, here), '.endr']
        return self.instruction(op, rest, here)

    def times_split(self, rest):
        """«times ВЫРАЖЕНИЕ команда»: команда начинается со слова, перед которым выражение уже закончено."""
        depth, last, at = 0, '', 0
        for t in TOKEN.findall(rest):
            if t.strip():
                if not depth and re.match(r'[A-Za-z]', t) and last and re.match(r'[\w)$.]', last[-1]):
                    return rest[:at], rest[at:]
                depth += (t == '(') - (t == ')')
                last = t
            at += len(t)
        raise SystemExit(f'nasm_lite: не понял times {rest}')

    def imm(self, v, size):
        return ', '.join(str(b) for b in (v & ((1 << 8 * size) - 1)).to_bytes(size, 'little'))

    def is_plain(self, a):
        """Довод — число или выражение (не регистр и не память)."""
        return '[' not in a and a.lower() not in REGS

    def instruction(self, op, rest, here):
        out = []
        short = False                       # был префикс a16 в 32-разрядном коде: адрес — два байта
        while op in PREFIX or op in ('o16', 'o32', 'a16', 'a32') or op in ('cs', 'ds', 'es', 'ss', 'fs', 'gs'):
            if op[0] in 'oa' and op[1:].isdigit():
                if int(op[1:]) != self.bits:
                    short |= op == 'a16'
                    out.append('.byte ' + ('0x66' if op[0] == 'o' else '0x67'))
            elif op in PREFIX:
                out.append('.byte ' + {'lock': '0xf0', 'repne': '0xf2', 'repnz': '0xf2'}.get(op, '0xf3'))
            else:
                out.append('.byte ' + {'es': '0x26', 'cs': '0x2e', 'ss': '0x36', 'ds': '0x3e', 'fs': '0x64', 'gs': '0x65'}[op])
            if not rest:
                return out
            word = rest.split(None, 1)
            op, rest = word[0].lower(), word[1].strip() if len(word) > 1 else ''
        args = split_args(rest)
        wide = self.bits == 32
        fixed = {'iret': 0xcf, 'iretd': 0xcf, 'iretw': 0xcf, 'pushf': 0x9c, 'pushfd': 0x9c, 'pushfw': 0x9c, 'popf': 0x9d, 'popfd': 0x9d,
                 'popfw': 0x9d, 'pusha': 0x60, 'pushad': 0x60, 'pushaw': 0x60, 'popa': 0x61, 'popad': 0x61, 'popaw': 0x61, 'retf': 0xcb,
                 'ret': 0xc3, 'retn': 0xc3, 'leave': 0xc9}
        if op in fixed and not args:
            size = 32 if op.endswith('d') else 16 if op.endswith('w') else self.bits
            return out + ['.byte ' + ('0x66, ' if size != self.bits else '') + str(fixed[op])]
        if op in ('retf', 'ret', 'retn'):
            return out + [f'.byte {0xca if op == "retf" else 0xc2}, {self.imm(self.value(args[0], here), 2)}']
        # сегментные регистры: clang добавляет к PUSH/POP/MOV префикс 66h, а проверки считают байты и слова стека
        low = [re.sub(r'^(word|dword)\s+', '', a.lower()) for a in args]
        if op in ('push', 'pop') and low and low[0] in SREGS:
            k = SREGS.index(low[0])
            pre = '0x66, ' if (args[0].lower().startswith('word') and wide) or (args[0].lower().startswith('dword') and not wide) else ''
            code = f'{6 + 8 * k + (op == "pop")}' if k < 4 else f'0x0f, {0xa0 + 8 * (k - 4) + (op == "pop")}'
            return out + [f'.byte {pre}{code}']
        if op == 'mov' and len(low) == 2 and low[0] in SREGS and low[1] in WORDS + DWORDS:
            reg = (WORDS if low[1] in WORDS else DWORDS).index(low[1])
            return out + [f'.byte 0x8e, {0xc0 | SREGS.index(low[0]) << 3 | reg}']
        # короткий адрес без регистров в 32-разрядном коде: clang пишет его четырьмя байтами
        m = re.match(r'\[\s*word\s+([^\]]+)\]$', low[1]) if op == 'mov' and len(low) == 2 else None
        if not m and short and op in ('mov', 'pop'):
            m = re.match(r'\[([^\]]+)\]$', low[-1])
            if m and any(t.lower() in REGS for t in TOKEN.findall(m[1])):
                m = None
        if m and op == 'pop':
            return out + [f'.byte 0x8f, 0x06, {self.imm(self.value(m[1], here), 2)}']
        if m and wide and low[0] in ('eax', 'ax', 'al'):
            pre = {'eax': '', 'ax': '0x66, ', 'al': ''}[low[0]]
            return out + [f'.byte {pre}{0xa0 if low[0] == "al" else 0xa1}, {self.imm(self.value(m[1], here), 2)}']
        # и наоборот: длинный адрес без регистров в 16-разрядном коде clang молча обрезает до двух байтов
        m = re.match(r'(byte |word |dword )?\s*\[\s*(?:([a-z]s)\s*:)?\s*dword\s+([^\]]+)\]$', low[-1] if op == 'mov' else args[0], re.I) \
            if op in ('mov', 'inc') and args and not wide else None
        if m and (op == 'inc' or low[0] in ('eax', 'ax', 'al')):
            pre = [{'es': 0x26, 'cs': 0x2e, 'ss': 0x36, 'ds': 0x3e, 'fs': 0x64, 'gs': 0x65}[m[2].lower()]] if m[2] else []
            kind = {'eax': 'dword', 'ax': 'word', 'al': 'byte'}[low[0]] if op == 'mov' else m[1].strip().lower()
            pre += ([0x66] if kind == 'dword' else []) + [0x67]
            pre += [0xa0 if kind == 'byte' else 0xa1] if op == 'mov' else [0xfe if kind == 'byte' else 0xff, 0x05]
            return out + [f'.byte {", ".join(map(str, pre))}, {self.imm(self.value(m[3], here), 4)}']
        if op == 'push' and len(args) == 1:
            m = re.match(r'(?:strict\s+)?(byte|word|dword)?\s*(.*)$', args[0], re.I)
            if self.is_plain(m[2]) and '[' not in m[2]:
                kind = (m[1] or '').lower()
                size = 32 if kind == 'dword' else 16 if kind == 'word' else self.bits
                v = self.value(m[2], here)
                pre = '0x66, ' if size != self.bits else ''
                full = 1 << size
                signed = (v & (full - 1)) - (full if v & (full >> 1) else 0)
                if -128 <= signed < 128:
                    return out + [f'.byte {pre}0x6a, {signed & 255}']
                return out + [f'.byte {pre}0x68, {self.imm(v, size // 8)}']
        if JUMPS.match(op) and len(args) == 1:
            a = args[0]
            m = re.match(r'(?:(word|dword|far)\s+)*([^\[\]]+):([^\[\]]+)$', a, re.I)
            if m:                                               # дальний переход: селектор:смещение
                kinds = re.findall(r'\b(word|dword)\b', a.split(':')[0], re.I)
                size = {'word': 16, 'dword': 32}[kinds[0].lower()] if kinds else self.bits
                sel = re.sub(r'\b(word|dword|far)\b', '', a.split(':')[0], flags=re.I)
                return out + [f'.byte {"0x66, " if size != self.bits else ""}{0x9a if op == "call" else 0xea}, '
                              f'{self.imm(self.value(m[3], here), size // 8)}, {self.imm(self.value(sel, here), 2)}']
            a = re.sub(r'^(short|near|strict)\s+', '', a, flags=re.I)
            a = re.sub(r'^(short|near|strict)\s+', '', a, flags=re.I)
            if '[' in a:
                far = 'far' in a.lower().split('[')[0]
                a = re.sub(r'\bfar\b', '', a, flags=re.I).strip()
                size = 'dword' if re.match(r'dword', a, re.I) or (wide and not re.match(r'word', a, re.I)) else 'word'
                a = self.operand(re.sub(r'^(dword|word)\s*', '', a, flags=re.I), here)
                if far:
                    return out + [f'l{op} {"fword" if size == "dword" else "dword"} ptr {a}']
                return out + [f'{op} {size} ptr {a}']
            if a.lower() in REGS:
                return out + [f'{op} {a}']
            if re.fullmatch(r'\.\.@\w+|\.?[A-Za-z_?][\w.@?$]*', a) and self.full(a) not in self.equ:
                self.jumps.add(self.full(a))
                if op == 'call' and not wide:                   # clang пишет здесь 32-разрядный CALL
                    return out + ['.byte 0xe8', f'.short {{{self.full(a)}}} - . - 2']
                return out + [f'{op} {{{self.full(a)}}}']
            return out + [f'{op} __start + {self.value(a, here) - self.org}']
        return out + [op + ' ' + ', '.join(self.operand(a, here) for a in args)]

    def operand(self, a, here):
        a = re.sub(r'\b(strict|near|short)\b\s*', '', a, flags=re.I).strip()
        if a.lower() in REGS:
            return a
        m = re.match(r'(?:(byte|word|dword|qword|tword|fword)\s*)?\[(.*)\]$', a, re.I)
        if m:
            inner = m[2].strip()
            seg = re.match(r'(cs|ds|es|ss|fs|gs)\s*:(.*)$', inner, re.I)
            if seg:
                inner = seg[2].strip()
            width = re.match(r'(byte|word|dword)\s+(.*)$', inner, re.I)
            if width:
                inner = width[2]
            # регистры отдельно, числа и метки — сложить
            parts, total = [], []
            for sign, term in re.findall(r'([+-]?)\s*((?:\([^)]*\)|[^+\-()])+)', inner):
                term = term.strip()
                if any(t.lower() in REGS for t in TOKEN.findall(term)):
                    f = [t.strip() for t in term.split('*')]
                    if len(f) == 2 and f[0].lower() not in REGS:
                        f = f[::-1]
                    parts.append(f[0] if len(f) == 1 else f'{f[0]}*{self.value(f[1], here)}')
                else:
                    total.append(f'{sign or "+"}({term})')
            disp = self.value(''.join(total), here) if total else 0
            wide = any(re.match(r'e', p, re.I) for p in parts)
            if not parts:
                disp &= 0xffffffff
                body = str(disp)
            else:
                body = ' + '.join(parts)
                lim = 32 if wide else 16
                disp &= (1 << lim) - 1
                if disp >> (lim - 1):
                    disp -= 1 << lim
                if disp:
                    body += f' {"+" if disp > 0 else "-"} {abs(disp)}'
            size = f'{m[1].lower()} ptr ' if m[1] else ''
            return f'{size}{seg[1] + ":" if seg else "ds:" if not parts else ""}[{body}]'
        m = re.match(r'(byte|word|dword)\s+(.*)$', a, re.I)
        if m:
            a = m[2]
            if a.lower() in REGS:
                return a
        return str(self.value(a, here))

    def assemble(self, work, name):
        for turn in range(12):
            self.jumps = set()
            text = self.listing()
            for j in self.jumps:
                if j not in self.names:
                    raise SystemExit(f'nasm_lite: нет метки {j}')
            text = re.sub(r'\{([^{}\n]+)\}', lambda m: self.names[m[1]], text)
            src, obj, img, elf = (work / f'{name}{x}' for x in ('.s', '.o', '.img', '.elf'))
            src.write_text(text, encoding='latin-1', newline='\n')
            p = subprocess.run([LLVM / 'clang.exe', '--target=i386-unknown-none-elf', '-c', src, '-o', obj], capture_output=True, text=True)
            if p.returncode:
                raise SystemExit(p.stderr[:3000])
            for fmt, dest in (('binary', img), (None, elf)):
                p = subprocess.run([LLVM / 'ld.lld.exe', '--image-base=0', '-Ttext', hex(self.org), '-e', hex(self.org), *(['--oformat', fmt] if fmt else []),
                                    '-o', dest, obj], capture_output=True, text=True)
                if p.returncode:
                    raise SystemExit(p.stderr[:3000])
            at = {}
            for line in subprocess.run([LLVM / 'llvm-nm.exe', elf], capture_output=True, text=True).stdout.splitlines():
                f = line.split()
                if len(f) == 3:
                    at[f[2]] = int(f[0], 16)
            labels = {k: at[v] for k, v in self.names.items()}
            unknown = [u for u in self.used if u not in labels]
            if unknown:
                raise SystemExit(f'nasm_lite: неизвестные имена {unknown}')
            if labels == self.labels:
                return img.read_bytes()
            self.labels = labels
        raise SystemExit('nasm_lite: адреса не сошлись')


def assemble(path, work):
    return Program(Path(path)).assemble(Path(work), Path(path).stem)


if __name__ == '__main__':
    data = assemble(sys.argv[1], sys.argv[3] if len(sys.argv) > 3 else Path(sys.argv[2]).parent)
    Path(sys.argv[2]).write_bytes(data)
    print(len(data), 'байт')
