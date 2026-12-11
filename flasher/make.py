#!/usr/bin/env python3
"""Builds the devices' firmware and gathers it with the flasher's page into a folder that any web host can serve (docs/flasher.md).

    python3 flasher/make.py <folder> [--builds <folder of builds>] [--bench] [--page]

Needs ESP-IDF's environment (export.sh), npm and cmake. The firmware is for real games, at full radio power; --bench builds
what a plain build does, for the bench. What other commits built stays in <folder>, to be chosen; --page gathers the page only.
"""
import argparse
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess

here = pathlib.Path(__file__).resolve().parent
repo = here.parent
devices = ['semaphore', 's3-root', 'rg_box']
chips = {'esp32': 'ESP32', 'esp32c3': 'ESP32-C3', 'esp32s3': 'ESP32-S3'}

arguments = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
arguments.add_argument('out', type=pathlib.Path)
arguments.add_argument('--builds', type=pathlib.Path, default=pathlib.Path.home() / '.cache/tet-flasher/builds')
arguments.add_argument('--bench', action='store_true')
arguments.add_argument('--page', action='store_true')
arguments.add_argument('-j', default='3')
options = arguments.parse_args()
out = options.out.resolve()
power = 'bench' if options.bench else 'field'


def run(*command, **kwargs):
    subprocess.run([str(part) for part in command], check=True, **kwargs)


def git(*command):
    return subprocess.run(['git', '-C', repo, *command], check=True, capture_output=True, text=True).stdout.strip()


def build(device, version):
    source, directory = repo / 'devices' / device, options.builds / f'{device}-{power}'
    defaults = [source / 'sdkconfig.defaults'] + ([] if options.bench else [repo / 'devices/common/field.defaults'])
    target = re.search('CONFIG_IDF_TARGET="(.*)"', defaults[0].read_text())[1]
    # One that an earlier build made would go on over changed defaults.
    config, wanted = directory / 'sdkconfig', '\n'.join(path.read_text() for path in defaults)
    kept = directory / 'defaults.txt'
    directory.mkdir(parents=True, exist_ok=True)
    if not kept.exists() or kept.read_text() != wanted:
        config.unlink(missing_ok=True)
    kept.write_text(wanted)

    extra = [f'-D{name}={os.environ[name]}' for name in ('FETCHCONTENT_SOURCE_DIR_MQUICKJS',) if name in os.environ]
    run('cmake', '-G', 'Ninja', '-S', source, '-B', directory, f'-DIDF_TARGET={target}', f'-DSDKCONFIG={config}',
        '-DSDKCONFIG_DEFAULTS=' + ';'.join(map(str, defaults)), f'-DPROJECT_VER={version}', *extra)
    run('cmake', '--build', directory, '-j', options.j)

    settings = config.read_text()
    assert (int(re.search(r'CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=(\d+)', settings)[1]) > 10) == (power == 'field')
    flasher = json.loads((directory / 'flasher_args.json').read_text())
    files = []
    for part in ('bootloader', 'partition-table', 'app'):
        data = (directory / flasher[part]['file']).read_bytes()
        assert len(data) % 4 == 0
        path = out / 'firmware' / f'{version}-{power}' / device / f'{part}.bin'
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        files.append({'path': str(path.relative_to(out)), 'address': int(flasher[part]['offset'], 16), 'size': len(data),
                      'md5': hashlib.md5(data).hexdigest()})

    assert version.encode() in (out / files[2]['path']).read_bytes()[:512]  # Where an image says its version.
    return {'device': device, 'chip': chips[target], 'flash': flasher['flash_settings']['flash_size'],
            'psram': 'CONFIG_SPIRAM=y' in settings, 'files': files}


out.mkdir(parents=True, exist_ok=True)
if not options.page:
    commit = git('rev-parse', '--short=8', 'HEAD')
    if git('status', '--porcelain', '--untracked-files=no', '--', ':!flasher', ':!*.md'):
        commit += '+'
    number = (repo / 'devices/VERSION').read_text().strip()
    version = f'{number}-{commit}'
    built = {'version': number, 'commit': commit, 'date': git('log', '-1', '--format=%cs'), 'power': power,
             'devices': [build(device, version) for device in devices]}
    (out / 'firmware' / f'{version}-{power}' / 'build.json').write_text(json.dumps(built, indent=1))

# Newest first.
every = [json.loads(path.read_text()) for path in (out / 'firmware').glob('*/build.json')]
order = {commit: i for i, commit in enumerate(git('log', '--format=%h', '--abbrev=8').split())}
every.sort(key=lambda it: (order.get(it['commit'].rstrip('+'), len(order)), it['power'] == 'bench'))
(out / 'firmware/versions.json').write_text(json.dumps(every))

# The page.
modules = options.builds / 'npm'
modules.mkdir(parents=True, exist_ok=True)
for name in ('package.json', 'package-lock.json'):
    shutil.copy(here / name, modules)
run('npm', 'ci', '--ignore-scripts', '--no-audit', '--no-fund', cwd=modules)
esptool = modules / 'node_modules/esptool-js'
shutil.copy(esptool / 'bundle.js', out / 'esptool.js')
(out / 'licenses.txt').write_text('\n\n'.join(f'{name}, in esptool.js\n\n{next((modules / "node_modules" / name).glob("LICENSE*")).read_text()}'
                                                 for name in ('esptool-js', 'pako', 'atob-lite')))
for name in ('index.html', 'app.js', 'flash.js', 'texts.js', 'style.css', 'manifest.webmanifest'):
    shutil.copy(here / name, out)
for size in (192, 512):
    shutil.copy(repo / f'admin/offline/icon-{size}.png', out)
run('cmake', f'-DOUT={out}', '-DNAME=tet-flasher', '-P', repo / 'admin/offline/keep.cmake')
