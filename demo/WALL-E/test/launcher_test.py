"""Execute the assembled loader against the SDK's ESP SPI model (requires z80)."""
import argparse
import sys
from pathlib import Path

sys.dont_write_bytecode = True
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--project', type=Path, default=Path(__file__).resolve().parents[1])
# корень репозитория VDAC4: test -> WALL-E -> demo -> VDAC4
parser.add_argument('--board', type=Path, default=Path(__file__).resolve().parents[3])
args = parser.parse_args()
sdk_tests = args.board / 'ESP32 S3 Zero N8R8/Network/tests'
sys.path.insert(0, str(sdk_tests))
import test_esp_app_spg_z80 as base

base.BIN = args.project / 'launcher/build/esp_app.bin'
base.SYM = args.project / 'launcher/build/esp_app.sym'
base.ELF = args.project / '_SD/ROOMTEST.ELF'


class App(base.ModuleEsp):
    def __call__(self, cmd, data):
        if cmd == 0xe0:
            assert len(data) == 3
            self.commands.append(cmd)
            return base.frame(0xf1, b'\1')
        return super().__call__(cmd, data)


for name, options in [('upload', {}), ('cached', {'cached': True}),
                      ('cache refusal', {'refuse': True}),
                      ('start failure', {'cached': True, 'start_fail': True})]:
    h = base.SpgMachine()
    h.app = App(**options)
    m = h.machine
    m.pc = h.symbols['Start']
    for step in range(1000):
        m.ticks_to_stop = 1000000
        event = m.run()
        if event & 2 and m.pc == h.symbols['Halt']:
            break
    else:
        raise AssertionError((name, 'loader stuck', hex(m.pc), h.border, h.app.commands))
    assert h.app.commands[0] == base.CMD_APP_STOP
    if name in ('upload', 'cached'):
        assert h.app.started == 'ROOMTEST.ELF'
        assert h.border[-1] == 0
        assert h.vconfig == [4, 0]
        assert h.app.commands[-1] == base.CMD_APP_STOP
        if name == 'upload':
            assert bytes(h.app.data) == base.ELF.read_bytes()
            assert h.app.committed
            assert h.border == [1, 3, 6, 5, 7, 4, 0]
        else:
            assert not h.app.data and not h.app.committed
    else:
        assert h.app.started is None and h.border[-1] == 2
        assert h.memory[h.symbols['LastStage']] == (0x86 if name == 'cache refusal' else 0x84)
        assert h.vconfig == ([0] if name == 'cache refusal' else [4, 0])
    print('PASS', name, 'ELF bytes:', len(h.app.data), 'border:', h.border)
