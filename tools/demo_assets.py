"""Rebuild the console demos and the BAPP installer payload; never consume previous firmware/build outputs."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys


def verify(out, manifest):
    for line in manifest.read_text(encoding='ascii').splitlines():
        expect, name = line.split('  ')
        path = out / name
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != expect:
            raise ValueError(f'demo asset mismatch: {name}: {actual} (v1983: {expect})')


def icons(sdk, src, dest):
    from PIL import Image  # SDK's no-Pillow fallback uses a different filter; do not silently switch.
    sys.path.insert(0, str(sdk))
    import build
    for d in sorted(src.glob('*/icon.png')):
        for size in (40, 56):
            build.icon_bin(d, size, dest / d.parent.name / f'icon-{size}.bin')
    print('Icon encoder: Pillow', Image.__version__)


def prepare(board, shared, out, tc):
    src = board / 'resources/demo'
    sdk = shared / 'app-sdk'
    apps, console = out / 'apps', out / 'console'
    console.mkdir(parents=True)
    shutil.copyfile(src / 'font/BoBoSerifSC-Base.ttf', console / 'BoBoSerifSC-Base.ttf')
    for app in ('lua-2048', 'ink-2048', 'ink-calc', 'ink-dice', 'ink-lights', 'ink-sudoku'):
        origin = (sdk / 'apps' if app == 'lua-2048' else src / 'ink-v1') / app
        for name in ('app.json', 'main.lua'):
            data = (origin / name).read_bytes().replace(b'\r\n', b'\n')
            if app != 'ink-lights':
                (apps / app).mkdir(parents=True, exist_ok=True)
                (apps / app / name).write_bytes(data)
            if app in ('lua-2048', 'ink-dice', 'ink-lights'):
                (console / app).mkdir(exist_ok=True)
                (console / app / name).write_bytes(data.replace(b'\n', b'\r\n') if app == 'lua-2048' else data)
    py = os.getenv('BOBO_ICON_PYTHON') or sys.executable
    subprocess.run([py, '-B', '-I', __file__, sdk, src / 'ink-v1', apps], check=True)
    # app-sdk's own host API check, compiler and strip. Force its first-choice SF57 tool directory.
    dev = out / 'devtest'
    subprocess.run([sys.executable, '-B', '-I', sdk / 'build.py', sdk / 'examples/devtest', '--target', 'sf57', '--out', dev],
                   env=dict(os.environ, BOBO_TOOLCHAIN_SF57=str(tc)), check=True)
    shutil.copytree(dev / 'sf57/bobo-devtest', apps / 'bobo-devtest')
    manifest = apps / 'bobo-devtest/app.json'
    manifest.write_bytes(manifest.read_bytes().replace(b'\r\n', b'\n').replace(b'\n', b'\r\n'))
    for name in ('elf-badimport', 'elf-unknown'):
        dest = apps / name
        dest.mkdir()
        dbg = out / (name + '.debug.elf')
        subprocess.run([tc / 'arm-none-eabi-gcc.exe', '-mcpu=cortex-m33', '-mthumb', '-mfpu=fpv5-sp-d16',
                        '-mfloat-abi=hard', '-mlong-calls', '-Os', '-fPIC', '-fvisibility=hidden', '-nostartfiles',
                        '-nostdlib', '-shared', '-e', 'app_main', '-Wl,--gc-sections', '-Wl,-z,max-page-size=0x4',
                        src / 'loader-tests' / (name + '.c'), '-o', dbg], check=True)
        subprocess.run([tc / 'arm-none-eabi-strip.exe', '--strip-unneeded', '--remove-section=.comment',
                        '--remove-section=.dynamic', '--remove-section=.hash', '--remove-section=.ARM.attributes',
                        '-o', dest / 'app.elf', dbg], check=True)
        info = dict(id=name, name=name, name_en=name, version='0.0.1', api=1, elf='app.elf')
        (dest / 'app.json').write_bytes((json.dumps(info) + '\r\n').encode('ascii'))

    entries = sorted(apps.glob('*/*'))
    blob = bytearray(b'BAPP' + struct.pack('<I', len(entries)))
    for path in entries:
        for value in (path.parent.name.encode(), path.name.encode()):
            blob += struct.pack('<H', len(value)) + value
        data = path.read_bytes()
        blob += struct.pack('<I', len(data)) + data
        blob += b'\0' * (-len(blob) % 4)
    (out / 'step9_apps.bin').write_bytes(blob)
    verify(out, src / 'v1983.sha256')
    print(f'Verified {len(entries)} installer entries, complete BAPP and console resources against v1983.')


if __name__ == '__main__':
    try:
        icons(*(Path(p) for p in sys.argv[1:]))
    except ImportError as e:
        sys.exit(f'{e}: set BOBO_ICON_PYTHON to a Python with Pillow installed')
