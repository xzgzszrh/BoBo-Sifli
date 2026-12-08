"""Offline A/B build driver. Run in the vendor's activated GCC environment, not PlatformIO."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from demo_assets import prepare as prepare_demos
from fwsrc_lock import archive, export, git, read, resolve

ROOT = Path(__file__).resolve().parents[1]
PLATFORM = '74d2dafe859489de1b9962bb636a4079c42a0b2e'
SDK = 'f0cb4ac0dfaf07a19b1a632717b80b60f4f22885'
BOARD = 'sf32lb57-epd-gyd7n6_hcpu'
WAVE = 'src/boards/epd_e0470a03_57x/waveform/epd_waveform.bin'


def directory(name):
    if not os.environ.get(name):
        raise ValueError(f'set {name} (see README)')
    p = Path(os.environ[name]).resolve(strict=True)
    if not p.is_dir():
        raise ValueError(f'{name}: not a directory: {p}')
    return p


def files(root, paths):
    for name in paths:
        p = root / name
        if not p.is_file() or not p.stat().st_size:
            raise ValueError(f'missing or empty: {p}')
        with p.open('rb') as f:
            if f.read(45).startswith(b'version https://git-lfs.github.com/spec/v1'):
                raise ValueError(f'Git LFS pointer instead of file content: {p}')


def checkout_vendor(source, dest, sha):
    # Some SDK SConscripts rewrite tracked sources (e.g. mbedTLS's tls_certificate.c).
    # Clone from local Git objects, not a directory copy: no old objects/config/edited SDK sources.
    if Path(git(source, 'rev-parse', '--show-toplevel')).resolve() != source:
        raise ValueError(f'{source}: submodule not initialized')
    git(source, 'cat-file', '-e', sha + '^{commit}')
    subprocess.run(['git', '-c', 'core.longpaths=true', 'clone', '--quiet', '--local', '--shared',
                    '--no-checkout', str(source), str(dest)], check=True)
    git(dest, '-c', 'core.longpaths=true', '-c', 'core.autocrlf=false', 'checkout', '--quiet', '--detach', sha)


def stage_vendor(source, dest):
    checkout_vendor(source, dest, PLATFORM)
    sdk = dest / 'SiFli-SDK'
    checkout_vendor(source / 'SiFli-SDK', sdk, SDK)
    for sub in ('middleware/bluetooth', 'tools/SiliconSchema'):
        checkout_vendor(source / 'SiFli-SDK' / sub, sdk / sub, git(sdk, 'rev-parse', 'HEAD:' + sub))
    # SCons imports 'building' through PYTHONPATH; it must not load the installed checkout's copy.
    os.environ.update(SIFLI_PLATFORM=str(dest), SIFLI_SDK=str(sdk), SIFLI_SDK_PATH=str(sdk),
                      SIFLI_SDK_BOARD_SEARCH_PATH=str(dest / 'boards'), PYTHONPATH=str(sdk / 'tools/build'),
                      SIFLI_SILICON_SCHEMA=str(sdk / 'tools/SiliconSchema'))
    os.environ['PATH'] = str(sdk / 'tools') + os.pathsep + os.environ['PATH']
    files(dest, [WAVE, 'src/boards/controls/buttons.c', 'boards/sf32lb57-epd-gyd7n6/hcpu/board.conf'])
    files(sdk, ['tools/build/building.py', 'external/lvgl_v9/src/libs/tiny_ttf/stb_truetype_htcw.h',
                'customer/boards/sf32lb52-nano_base/battery_table.c',
                'customer/peripherals/wifi/aic8800d40-n/lib/libaic8800_driver.a',
                'external/mbedtls_228/ports/src/tls_certificate.c'])


def inspect_sdk():
    platform = directory('SIFLI_PLATFORM')
    sdk = directory('SIFLI_SDK')
    if sdk != (platform / 'SiFli-SDK').resolve() or os.environ.get('RTT_CC') != 'gcc':
        raise ValueError('activate SiFli-SDK under SIFLI_PLATFORM with its GCC profile')
    if git(sdk, 'rev-parse', 'HEAD') != SDK or git(platform, 'rev-parse', 'HEAD') != PLATFORM:
        raise ValueError(f'activate platform {PLATFORM} with SDK {SDK}')
    tc = directory('RTT_EXEC_PATH')
    for tool in ('gcc', 'g++', 'as', 'ar', 'ld', 'objcopy', 'strip', 'objdump', 'c++filt'):
        files(tc, ['arm-none-eabi-' + tool + '.exe'])
    gcc = subprocess.check_output([tc / 'arm-none-eabi-gcc.exe', '-dumpfullversion'], text=True).strip()
    import SCons
    if gcc != '14.2.1' or SCons.__version__ != '4.10.1' or sys.version_info[:2] != (3, 13):
        raise ValueError(f'need SDK Python 3.13 / SCons 4.10.1 / GCC 14.2.1; got {sys.version}, {SCons.__version__}, {gcc}')
    if Path(sys.prefix).resolve() != directory('SIFLI_SDK_PYTHON_ENV_PATH'):
        raise ValueError('python is not from the activated SDK environment')
    if str(sdk / 'tools' / 'build').lower() not in [str(Path(p).resolve()).lower() for p in sys.path if p]:
        raise ValueError('SDK tools/build missing from PYTHONPATH; activate the SDK first')
    return platform, tc, {'platform': PLATFORM, 'sdk': SDK, 'gcc': gcc, 'scons': SCons.__version__, 'python': sys.version.split()[0]}


def libraries():
    aj, png = directory('BOBO_ARDUINOJSON'), directory('BOBO_PNGDEC')
    files(aj, ['src/ArduinoJson.h', 'library.json'])
    files(png, ['library.properties'] + ['src/' + f for f in ('PNGdec.h', 'PNGdec.cpp', 'adler32.c', 'crc32.c',
          'infback.c', 'inffast.c', 'inflate.c', 'inftrees.c', 'zutil.c')])
    if json.loads((aj / 'library.json').read_text(encoding='utf-8')).get('version') != '7.4.2':
        raise ValueError(f'{aj}: need ArduinoJson 7.4.2')
    if 'version=1.1.6' not in (png / 'library.properties').read_text(encoding='utf-8').splitlines():
        raise ValueError(f'{png}: need PNGdec 1.1.6')
    return aj, png


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


# Source baselines of the versioned libraries used for the v1983 comparison. Only src/ is compiled.
LIBRARIES = {'ArduinoJson-7.4.2': '06cfb8c264af49a87ef1f54f1dd5b1b51e1d901c22add73e5380641c7551fe2f',
             'PNGdec-1.1.6': 'a3bc5d32dfb76b78e1518549254d608ddede9e13c6f214eee28a362098261de4'}


def copy_sources(src, dest, name):
    # Hash the actual staged inputs: sorted POSIX names and LF-normalized *source* content.
    root = dest / 'src'
    shutil.copytree(src / 'src', root, ignore=shutil.ignore_patterns('*.o', '*.a', '__pycache__', '*.env', '.env.*'))
    h = hashlib.sha256()
    for f in sorted(root.rglob('*'), key=lambda p: p.relative_to(root).as_posix()):
        if f.is_file():
            content = hashlib.sha256(f.read_bytes().replace(b'\r\n', b'\n')).hexdigest()
            h.update((f.relative_to(root).as_posix() + '\0' + content + '\n').encode())
    if h.hexdigest() != LIBRARIES[name]:
        raise ValueError(f'{name}: src tree differs from the tested input: {h.hexdigest()} (need {LIBRARIES[name]})')
    return h.hexdigest()


def check_env_file(path):
    if path is not None and not path.is_file():
        raise ValueError('--env-file must name an existing file')
    return path.resolve() if path is not None else None


def prepare_cloud_config(shared, dest, env_file):
    # Only the locked generator handles values. Never stage the input file or expose its
    # contents in SCons flags, subprocess diagnostics or the public input receipt.
    dest.mkdir(parents=True, exist_ok=False)
    header = dest / 'BoboCloudConfig.h'
    cmd = [sys.executable, '-I', '-B', shared / 'scripts/gen_cloud_config.py', '--output', header]
    if env_file is not None:
        cmd += ['--env-file', env_file]
    clean_env = {k: v for k, v in os.environ.items() if not k.upper().startswith('BOBO_')}
    result = subprocess.run(cmd, cwd=dest, env=clean_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if result.returncode or not header.is_file() or not header.stat().st_size:
        header.unlink(missing_ok=True)
        raise ValueError('cloud config generation failed; check the firmware pin and explicit configuration')
    return 'env-file' if env_file is not None else 'disabled'


def build(board, work, platform, tc, version, jobs):
    project = board / 'project-ab'
    b = project / ('build_' + BOARD)
    stubs = board / 'app/gen/unported_stubs.S'
    cmd = [sys.executable, '-m', 'SCons', '--board=' + BOARD, '--board_search_path=' + str(platform / 'boards'), '-j' + str(jobs)]
    for n in range(1, 4):
        log = work / f'scons-{n}.log'
        print('SCons ->', log, flush=True)
        with log.open('wb') as f:
            rc = subprocess.run(cmd, cwd=project, stdout=f, stderr=subprocess.STDOUT).returncode
        if not rc:
            break
        text = log.read_text(encoding='utf-8', errors='replace')
        print('\n'.join(text.splitlines()[-12:]), flush=True)
        if n == 3 or 'undefined reference to' not in text or not re.search(r'scons: \*\*\* \[[^\]]*main\.elf\]', text):
            raise ValueError(f'compile/link failed, see {log}')
        subprocess.run([sys.executable, '-I', board / 'tools/m6_stubs.py', log, stubs, b / 'bobo_app', '--toolchain', tc], check=True)
    files(b, ['ftab/ftab.bin', 'bootloader/bootloader.bin', 'main.bin', 'main.map'])
    allowed = set((board / 'app/allowed-stubs.txt').read_text().splitlines())
    actual = set(re.findall(r'^\s*\.weak\s+(\S+)', stubs.read_text() if stubs.exists() else '', re.M))
    if actual - allowed:
        raise ValueError(f'unreviewed new link stubs: {sorted(actual - allowed)}')
    print(f'{len(actual)} stubs; no longer needed: {sorted(allowed - actual)}')
    image = (b / 'main.bin').read_bytes()
    demos = work / 'demos'
    must_embed = [demos / 'step9_apps.bin', Path(os.environ['BOBO_PINNED_SOURCE']) / 'assets/fonts/BoBoSerifSC-Base.ttf',
                  board / 'third_party/fonts/Montserrat/Montserrat-Medium.ttf', board / 'third_party/esp-crt-bundle/x509_crt_bundle']
    for p in must_embed + [p for p in (demos / 'console').rglob('*') if p.is_file()]:
        if p.read_bytes() not in image:
            raise ValueError(f'missing embedded payload: {p}')
    tmp = work / 'packaging'
    tmp.mkdir()
    with (tmp / 'ftab_ab.txt').open('wb') as f:
        subprocess.run([sys.executable, '-I', board / 'tools/ab_ftab.py', 'make', b / 'ftab/ftab.bin', tmp / 'ftab_ab.bin'], stdout=f, check=True)
    bl = b / 'bootloader/bootloader.bin'
    if bl.stat().st_size > 0x10000:
        raise ValueError('bootloader exceeds its 64 KiB partition')
    shutil.copyfile(bl, tmp / 'bootloader.bin')
    subprocess.run([sys.executable, '-I', board / 'tools/make_slot_image.py', b, tmp / f'app-v{version}.bin'], check=True)
    tmp.rename(work / 'out')  # only a successful packaging round publishes the files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--check', action='store_true')
    group.add_argument('--version', type=int)
    parser.add_argument('--work', type=Path, required=True, help='new, non-existent output directory')
    parser.add_argument('--jobs', type=int, default=2)
    parser.add_argument('--env-file', type=Path, help='explicit cloud configuration file (default: services disabled)')
    a = parser.parse_args()
    env_file = check_env_file(a.env_file)
    if (a.version is not None and not 0 < a.version <= 2147483647) or a.jobs < 1:
        raise ValueError('version and jobs must be positive, version must fit int32')
    for name in ('BOBO_UI_SOURCE_DIR', 'BOBO_UI_SNAPSHOT', 'STEP9_SNAPSHOT',
                 'BOBO_SIFLI_READER_INK_STYLE', 'BOBO_WP_OFF', 'BOBO_TEST_APPS', 'SCONSFLAGS',
                 'CPATH', 'C_INCLUDE_PATH', 'CPLUS_INCLUDE_PATH', 'LIBRARY_PATH', 'GCC_EXEC_PREFIX', 'COMPILER_PATH'):
        if os.environ.get(name):
            raise ValueError(f'unset development override {name}')
    os.environ.update(GIT_OPTIONAL_LOCKS='0', GIT_NO_LAZY_FETCH='1', GIT_ALLOW_PROTOCOL='file', GIT_LFS_SKIP_SMUDGE='1', PYTHONDONTWRITEBYTECODE='1', PYTHONUTF8='1')
    work = a.work.resolve()
    if work.exists():
        raise ValueError(f'refusing to reuse {work}; specify a new work directory')
    fw = directory('BOBO_FIRMWARE_REPO')
    platform, tc, receipt = inspect_sdk()
    aj, png = libraries()
    for path in (work, tc):
        if re.search(r'[\s,]', str(path)):
            raise ValueError(f'use a short build/platform/toolchain path without spaces or commas: {path}')
    for base in (ROOT, fw, platform, aj, png, tc):
        if work.is_relative_to(base):
            raise ValueError(f'use a work directory outside {base}')
    if git(ROOT, 'status', '--porcelain', '--untracked-files=normal'):
        raise ValueError('commit bobo-sifli edits before building: the input is HEAD')
    pins = read(ROOT)
    if resolve(fw, pins['firmware']) != pins:
        raise ValueError('firmware gitlink and app/fwsrc.lock disagree')
    work.mkdir(parents=True)
    temp = work / 'tmp'
    temp.mkdir()
    os.environ.update(TEMP=str(temp), TMP=str(temp), CONAN_HOME=str(work / 'conan'),
                      PKGS_DIR=str(work / 'rt-pkg'), PKGS_ROOT=str(work / 'rt-pkg'))
    tree, shared = work / 'board', work / ('port-' + pins['firmware'][:8])
    receipt.update(pins, board_commit=git(ROOT, 'rev-parse', 'HEAD'), board=BOARD, version=a.version)
    archive(ROOT, tree, receipt['board_commit'])
    export(fw, pins, shared)
    cloud_dir = work / 'generated/cloud'
    receipt['cloud_config_mode'] = prepare_cloud_config(shared, cloud_dir, env_file)
    os.environ['BOBO_CLOUD_CONFIG_DIR'] = str(cloud_dir)
    stage_vendor(platform, work / 'p')
    platform = work / 'p'
    receipt['ArduinoJson-7.4.2-src'] = copy_sources(aj, work / 'json', 'ArduinoJson-7.4.2')
    receipt['PNGdec-1.1.6-src'] = copy_sources(png, work / 'png', 'PNGdec-1.1.6')
    os.environ.update(BOBO_PINNED_SOURCE=str(shared), BOBO_ARDUINOJSON=str(work / 'json'), BOBO_PNGDEC=str(work / 'png'),
                      SIFLI_PLATFORM=str(platform), SIFLI_SDK_BOARD_SEARCH_PATH=str(platform / 'boards'),
                      BOBO_TEST_VERSION=str(a.version or 1), BOBO_TEST_CRASH='0')
    files(tree, ['third_party/esp-crt-bundle/x509_crt_bundle', 'third_party/fonts/Montserrat/Montserrat-Medium.ttf'])
    files(shared, [s.strip() for s in (tree / 'app/sources.txt').read_text(encoding='utf-8-sig').splitlines()
                   if s.strip() and not s.lstrip().startswith('#')])
    files(shared, ['assets/fonts/BoBoSerifSC-Base.ttf', 'assets/fonts/OFL.txt', 'lib/BoboLua/include/BoboLua.h',
                   'freeink-sdk/libs/assets/Icons/include/Icon.h', 'app-sdk/host_symbols.json', 'app-sdk/apps/weread-skill/mcp.json'] +
                  [f'app-sdk/apps/{app}/{name}' for app in ('lua-2048', 'ink-lights', 'ink-dice') for name in ('app.json', 'main.lua')])
    prepare_demos(tree, shared, work / 'demos', tc)
    os.environ['BOBO_DEMO_DIR'] = str(work / 'demos')
    receipt['installer_sha256'] = digest(work / 'demos/step9_apps.bin')
    receipt['waveform_sha256'] = digest(platform / WAVE)
    (work / 'inputs.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')
    print('Inputs verified:', work / 'inputs.json', flush=True)
    if a.check:
        print('Preflight only. No image built.')
        return
    build(tree, work, platform, tc, a.version, a.jobs)
    (work / 'SHA256SUMS').write_text(''.join(f'{digest(p)}  out/{p.name}\n' for p in sorted((work / 'out').iterdir())), encoding='ascii')
    print('Built (not flashed):', work / 'out')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, ImportError, subprocess.CalledProcessError) as e:
        sys.exit(f'public build: {e}')
