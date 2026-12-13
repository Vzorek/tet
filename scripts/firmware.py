#!/usr/bin/env python3
"""Builds the firmware of every device in devices/ and publishes it with the flasher's page, the app and the admin page (docs/flasher.md).

    scripts/firmware.py build STAGE [--bench] [--dirty]     builds every firmware into STAGE: its parts, photos, entries.json
    scripts/firmware.py site SITE STAGE... [--studio DIR]   adds the builds in STAGE to the site in SITE: the flasher's page,
                                                            the app at app/, the admin page at admin/, firmware/index.json,
                                                            firmware/files/; drops old builds. DIR: a built Studio to use
                                                            (studio/dist), else it is built
    scripts/firmware.py publish [STAGE]                     builds (unless STAGE is given), adds it to the `firmware` branch
                                                            of origin, and pushes that branch: GitHub Pages serves it
    scripts/firmware.py check [REF]                         refuses a release whose tag is not v + devices/VERSION and the
                                                            tooling's version, and a ref that GitHub Pages would not deploy

A firmware is a folder of devices/ with CMakeLists.txt and main/; its device.json names it (devices/README.md). build needs
ESP-IDF's environment; site and publish need Node.js 24, npm, cmake and Emscripten (emcmake). Builds are for games, at full radio power, as a plain idf.py build is;
--bench builds with the bench's low power (-DTET_BENCH=ON), which site and publish refuse unless --bench is given to them too.
"""
import argparse
import datetime
import fnmatch
import hashlib
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

repo = pathlib.Path(__file__).resolve().parents[1]
schema = 1
# The roots a device type can be (docs/devices.md#one-of-them-is-the-root): alone, or as a computer root's gateway.
root_kinds = {'partial', 'full', 'full-via-computer'}
chips = {'esp32', 'esp32c2', 'esp32c3', 'esp32c5', 'esp32c6', 'esp32h2', 'esp32p4', 'esp32s2', 'esp32s3'}
photo_types = {'.webp', '.jpg', '.jpeg', '.png'}
photo_limit = 200 * 1024
# What a firmware's notices take from each component it is built of (docs/flasher.md#licences).
licence_names = ('LICENSE*', 'LICENCE*', 'COPYING*', 'NOTICE*')
page_files = ('index.html', 'app.js', 'flash.js', 'texts.js', 'style.css', 'manifest.webmanifest')
field_power = 20  # dBm, every device's sdkconfig.defaults


class Refused(Exception):
    """What is wrong, said so that whoever runs the script can mend it."""


def run(*command, **kwargs):
    return subprocess.run([str(part) for part in command], check=True, **kwargs)


def git(*command, root=repo, check=True):
    done = subprocess.run(['git', '-C', str(root), *command], check=check, capture_output=True, text=True)
    return done.stdout.strip()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def put(files, data, suffix):
    """Stores data in files/ under its hash; gives the name relative to files/'s parent."""
    name = f'{digest(data)[:20]}{suffix}'
    (files / name).write_bytes(data)
    return f'files/{name}'


# Devices.

def devices(root=repo):
    """Every firmware in root/devices: its folder, device.json and target. New folders need no change here."""
    found = []
    for folder in sorted((root / 'devices').iterdir()):
        if not (folder / 'CMakeLists.txt').is_file() or not (folder / 'main').is_dir():
            continue

        found.append(describe(folder))

    if not found:
        raise Refused(f'no firmware in {root / "devices"}')
    return found


def describe(folder):
    """A device folder's device.json, checked."""
    meta_path = folder / 'device.json'
    if not meta_path.is_file():
        raise Refused(f'{folder.name}: devices/{folder.name}/device.json is missing; devices/README.md says what it holds')
    try:
        meta = json.loads(meta_path.read_text())
    except json.JSONDecodeError as error:
        raise Refused(f'{folder.name}: device.json is not JSON: {error}')

    for key in ('name', 'description'):
        if not isinstance(meta.get(key), dict) or not {'en', 'cs'} <= meta[key].keys():
            raise Refused(f'{folder.name}: device.json needs "{key}" with "en" and "cs"')
    if meta.get('chip') not in chips:
        raise Refused(f'{folder.name}: device.json "chip" must be one of {", ".join(sorted(chips))}')
    defaults = folder / 'sdkconfig.defaults'
    target = re.search(r'^CONFIG_IDF_TARGET="(.*)"', defaults.read_text(), re.M) if defaults.is_file() else None
    if not target or target[1] != meta['chip']:
        raise Refused(f'{folder.name}: device.json says chip {meta["chip"]}, sdkconfig.defaults '
                      f'{target[1] if target else "no CONFIG_IDF_TARGET"}')

    root = meta.get('root')
    if not isinstance(root, list) or 'partial' not in root or not set(root) <= root_kinds or len(set(root)) != len(root):
        raise Refused(f'{folder.name}: device.json "root" must list the roots it can be: "partial", then "full" or '
                      f'"full-via-computer" or both')

    tested = meta.get('tested', True)
    if not isinstance(tested, bool):
        raise Refused(f'{folder.name}: device.json "tested" must be true or false')

    photos = meta.get('photos', [])
    if not isinstance(photos, list):
        raise Refused(f'{folder.name}: device.json "photos" must be a list of file names')
    for name in photos:
        path = folder / name
        if not path.is_file():
            raise Refused(f'{folder.name}: photo {name} is not in devices/{folder.name}')
        if path.suffix.lower() not in photo_types:
            raise Refused(f'{folder.name}: photo {name} must be WebP, JPEG or PNG')
        if path.stat().st_size > photo_limit:
            raise Refused(f'{folder.name}: photo {name} has {-(-path.stat().st_size // 1024)} KB, more than {photo_limit // 1024} KB')

    return {'folder': folder, 'device': folder.name, 'name': meta['name'], 'description': meta['description'],
            'chip': meta['chip'], 'root': root, 'tested': tested, 'photos': photos}


# Building.

def build(options):
    stage = options.stage.resolve()
    shutil.rmtree(stage, ignore_errors=True)
    (stage / 'files').mkdir(parents=True)

    dirty = git('status', '--porcelain', '--untracked-files=no')
    if dirty and not options.dirty:
        raise Refused('the checkout has changes that are not committed; commit them, or give --dirty for a build that is '
                      'not to be published')
    run(sys.executable, repo / 'scripts/bricks.py', 'check')

    commit = git('rev-parse', 'HEAD') + ('+' if dirty else '')
    branch = options.branch or os.environ.get('GITHUB_REF_NAME') or git('rev-parse', '--abbrev-ref', 'HEAD')
    if os.environ.get('GITHUB_REF_TYPE') == 'tag':
        check_tag(branch)
    if branch == options.branch_out:
        raise Refused(f'{branch} is the branch that firmware is published to, not one to build')
    common = {'commit': commit, 'branch': branch, 'version': (repo / 'devices/VERSION').read_text().strip(),
              'bricks': (repo / 'bricks.commit').read_text().strip(),
              'date': datetime.datetime.now(datetime.timezone.utc).replace(microsecond=0).isoformat().replace('+00:00', 'Z'),
              'power': 'bench' if options.bench else 'field'}
    entries = [build_device(device, common, stage / 'files', options) for device in devices()]
    (stage / 'entries.json').write_text(json.dumps(entries, indent=1) + '\n')
    print(f'{len(entries)} firmwares of {branch} {commit[:8]} in {stage}')


def build_device(device, common, files, options):
    folder, power = device['folder'], common['power']
    directory = options.builds.resolve() / f'{device["device"]}-{power}'
    # From the defaults alone, each time: an sdkconfig that an earlier build made would go on over them, and could keep the
    # bench's radio power (devices/common/power.cmake).
    config = directory / 'sdkconfig'
    directory.mkdir(parents=True, exist_ok=True)
    config.unlink(missing_ok=True)

    project_version = f'{common["version"]}-{common["commit"][:8]}'
    extra = [f'-D{name}={os.environ[name]}' for name in ('FETCHCONTENT_SOURCE_DIR_MQUICKJS', 'BRICKS_DIR') if name in os.environ]
    extra += ['-DCCACHE_ENABLE=1'] if os.environ.get('IDF_CCACHE_ENABLE') == '1' else []
    run('cmake', '-G', 'Ninja', '-S', folder, '-B', directory, f'-DIDF_TARGET={device["chip"]}', f'-DSDKCONFIG={config}',
        f'-DTET_BENCH={"ON" if options.bench else "OFF"}', f'-DPROJECT_VER={project_version}', *extra)
    run('cmake', '--build', directory, '-j', options.j)

    # Games need full power, the bench little (devices/common/radio_power.hpp).
    settings = config.read_text()
    power_set = int(re.search(r'^CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=(\d+)', settings, re.M)[1])
    if (power_set == field_power) != (power == 'field'):
        raise Refused(f'{device["device"]}: built with CONFIG_ESP_PHY_MAX_WIFI_TX_POWER={power_set}, not for {power}')

    flasher = json.loads((directory / 'flasher_args.json').read_text())
    parts = []
    for offset, name in sorted(flasher['flash_files'].items(), key=lambda item: int(item[0], 16)):
        data = (directory / name).read_bytes()
        parts.append({'offset': int(offset, 16), 'path': put(files, data, '.bin'), 'size': len(data), 'sha256': digest(data),
                      'md5': hashlib.md5(data).hexdigest()})
    app = (directory / flasher['app']['file']).read_bytes()
    if project_version.encode() not in app[:512]:  # Where an image says its version.
        raise Refused(f'{device["device"]}: the image does not say version {project_version}')

    settings_flash = flasher['flash_settings']
    return {'device': device['device'], 'name': device['name'], 'description': device['description'], 'chip': device['chip'],
            'root': device['root'], 'tested': device['tested'],
            'notices': put(files, notices(folder, directory).encode(), '.txt'),
            'flash': {'size': settings_flash['flash_size'], 'mode': settings_flash['flash_mode'], 'freq': settings_flash['flash_freq']},
            'psram': 'CONFIG_SPIRAM=y' in settings, **common, 'parts': parts,
            'photos': [put(files, (device['folder'] / name).read_bytes(), pathlib.Path(name).suffix.lower()) for name in device['photos']]}


def licence_texts(folder):
    """The licence files at the top of a folder, each with its name."""
    return [path for pattern in licence_names for path in sorted(folder.glob(pattern)) if path.is_file()]


def notices(folder, directory, idf=None):
    """A firmware's third-party notices: every component of its dependencies.lock (from managed_components/), every source
    that CMake fetched into the build directory (_deps/), ESP-IDF, and licence files in the device's own folder (the rg_box's
    fonts and sounds), each with its licence texts as found. bricks' components carry no licence file of their own: theirs
    is bricks' LICENSE, kept in scripts/notices/bricks.txt."""
    idf = pathlib.Path(idf or os.environ.get('IDF_PATH', '') or '/nonexistent')
    parts = [f'Third-party software in the Tet firmware of {folder.name}\n\nTet itself is under the GNU General Public License, '
             'version 3 or later: the LICENSE file of https://github.com/Vzorek/tet.\n']

    def section(title, files, note=''):
        texts = ''.join(f'\n--- {path.name}\n\n{path.read_text(errors="replace").strip()}\n' for path in files)
        parts.append(f'\n{"=" * 78}\n{title}\n{note}{texts}')

    lock = folder / 'dependencies.lock'
    components = re.findall(r'^  (\S+):\n((?:    .*\n)*)', lock.read_text(), re.M) if lock.is_file() else []
    without = {}  # git repository -> its components that have no licence file of their own
    for name, body in components:
        version = re.search(r'^    version: (.*)$', body, re.M)
        version = version[1].strip().strip("'") if version else ''
        source = re.search(r'^    source:\n((?:      .*\n)*)', body, re.M)
        git_url = re.search(r'^      git: (.*)$', source[1], re.M) if source else None
        if name == 'idf':
            copyright = idf / 'docs/en/COPYRIGHT.rst'
            section(f'ESP-IDF {version}', licence_texts(idf) if idf.is_dir() else [],
                    'Espressif IoT Development Framework, https://github.com/espressif/esp-idf: Apache License 2.0. The '
                    'third-party software that ESP-IDF carries, and its licences, are listed in its docs/en/COPYRIGHT.rst' +
                    (', below.\n' if copyright.is_file() else '.\n'))
            if copyright.is_file():
                section('ESP-IDF: docs/en/COPYRIGHT.rst', [copyright])
            continue

        found = folder / 'managed_components' / name.replace('/', '__')
        files = licence_texts(found) if found.is_dir() else []
        if not files and git_url:
            without.setdefault(git_url[1].strip(), []).append(f'{name} {version[:8]}')
            continue
        section(f'{name} {version}', files, '' if files else 'From the ESP Component Registry, '
                f'https://components.espressif.com/components/{name}: its licence is stated there.\n')

    for url, names in without.items():
        bricks = url.rstrip('/').removesuffix('.git').endswith('haberturdeur/bricks')
        section(f'{url}: {", ".join(names)}', [repo / 'scripts/notices/bricks.txt'] if bricks else [],
                '' if bricks else 'Its licence is that of this repository.\n')

    fetched = directory / '_deps'
    for source in sorted(fetched.glob('*-src')) if fetched.is_dir() else []:
        section(source.name.removesuffix('-src'), licence_texts(source))

    own = sorted(path for pattern in ('LICENSES.md', 'LICENSE-*.txt', 'SOURCE.md') for path in folder.rglob(pattern)
                 if 'managed_components' not in path.parts)
    if own:
        section(f'Files in devices/{folder.name}', [])
        parts[-1] += ''.join(f'\n--- {path.relative_to(folder)}\n\n{path.read_text().strip()}\n' for path in own)
    return ''.join(parts)


# The site.

def check_index(index):
    """Fails unless index is what docs/flasher.md says index.json is."""
    def need(condition, what):
        if not condition:
            raise Refused(f'index.json: {what}')

    need(index.get('schema') == schema, f'schema is not {schema}')
    need(isinstance(index.get('builds'), list), 'no list of builds')
    for build in index['builds']:
        where = f'{build.get("device")} of {build.get("branch")} {str(build.get("commit"))[:8]}'
        for key, kind in (('device', str), ('name', dict), ('description', dict), ('chip', str), ('flash', dict), ('psram', bool),
                          ('commit', str), ('branch', str), ('version', str), ('bricks', str), ('date', str), ('power', str),
                          ('parts', list), ('photos', list)):
            need(isinstance(build.get(key), kind), f'{where}: "{key}" is not a {kind.__name__}')
        need(build['chip'] in chips, f'{where}: chip {build["chip"]}')
        need(build['power'] in ('field', 'bench'), f'{where}: power {build["power"]}')
        need({'size', 'mode', 'freq'} <= build['flash'].keys(), f'{where}: flash needs size, mode, freq')
        need({'en', 'cs'} <= build['name'].keys(), f'{where}: name needs en, cs')
        need(build['parts'], f'{where}: no parts')
        for part in build['parts']:
            need(isinstance(part.get('offset'), int) and isinstance(part.get('size'), int) and
                 re.fullmatch('[0-9a-f]{64}', str(part.get('sha256'))) and re.fullmatch('[0-9a-f]{32}', str(part.get('md5'))) and str(part.get('path', '')).startswith('files/'),
                 f'{where}: part {part}')
        need(all(str(photo).startswith('files/') for photo in build['photos']), f'{where}: photos')
        need(isinstance(build.get('tested', True), bool), f'{where}: "tested" is not a bool')
        need(str(build.get('notices', 'files/')).startswith('files/'), f'{where}: notices')


def files_of(build):
    """The files a build's entry names: its parts, photos and notices."""
    return [part['path'] for part in build['parts']] + build['photos'] + ([build['notices']] if 'notices' in build else [])


def merge(index, entries, keep, main='main', branches=None):
    """index with entries added: of main the newest `keep` commits, of every other branch its newest, of no branch
    outside `branches` (when given). Newest first."""
    fresh = {(e['branch'], e['commit'], e['device']) for e in entries}
    builds = [b for b in index.get('builds', []) if (b['branch'], b['commit'], b['device']) not in fresh] + entries
    builds.sort(key=lambda b: (b['date'], b['device']), reverse=True)

    commits = {}  # branch -> its commits, newest first
    for b in builds:
        if b['commit'] not in commits.setdefault(b['branch'], []):
            commits[b['branch']].append(b['commit'])
    wanted = {(branch, commit) for branch, all in commits.items() if branches is None or branch in branches
              for commit in all[:keep if branch == main else 1]}
    return {'schema': schema, 'builds': [b for b in builds if (b['branch'], b['commit']) in wanted]}


def site(options):
    out = options.site.resolve()
    if out.is_dir() and any(out.iterdir()) and not (out / '.nojekyll').exists():
        raise Refused(f'{out} is not a site that this script made, and its files would be replaced')
    firmware = out / 'firmware'
    (firmware / 'files').mkdir(parents=True, exist_ok=True)
    index_path = firmware / 'index.json'
    index = json.loads(index_path.read_text()) if index_path.exists() else {'schema': schema, 'builds': []}
    if index.get('schema') != schema:
        index = {'schema': schema, 'builds': []}  # Nothing reads old formats.

    entries = []
    for stage in options.stages:
        stage = stage.resolve()
        added = json.loads((stage / 'entries.json').read_text())
        for entry in added:
            if entry['power'] != 'field' and not options.bench:
                raise Refused(f'{entry["device"]}: a bench build, with little radio power, is not published')
            if entry['commit'].endswith('+') and not options.bench:
                raise Refused(f'{entry["device"]}: built from uncommitted changes, not published')
            for path in files_of(entry):
                shutil.copy(stage / path, firmware / path)
        entries += added

    index = merge(index, entries, options.keep, options.main, set(options.branches.split(',')) | {e['branch'] for e in entries}
                  if options.branches else None)
    check_index(index)
    index_path.write_text(json.dumps(index, indent=1) + '\n')

    # Files of builds that are gone.
    used = {path for b in index['builds'] for path in files_of(b)}
    for path in (firmware / 'files').iterdir():
        if f'files/{path.name}' not in used:
            path.unlink()

    # The pages anew, all built before anything is replaced: nothing of earlier ones stays.
    flasher, admin = page(options.builds.resolve()), admin_page(options.builds.resolve(), options.j)
    app = app_page(options.builds.resolve(), options.j, admin, options.studio)
    for path in out.iterdir():
        if path.name != 'firmware':
            shutil.rmtree(path) if path.is_dir() else path.unlink()
    shutil.copytree(flasher, out, dirs_exist_ok=True)
    shutil.copytree(admin, out / 'admin')
    shutil.copytree(app, out / 'app')
    (out / '.nojekyll').write_text('')
    print(f'{len(index["builds"])} firmwares in {index_path}')


def page(builds):
    """The flasher's page, in a folder of builds: kept offline by its service worker, which knows only the page's own files."""
    here, modules, folder = repo / 'flasher', builds / 'npm', builds / 'page'
    modules.mkdir(parents=True, exist_ok=True)
    for name in ('package.json', 'package-lock.json'):
        shutil.copy(here / name, modules)
    run('npm', 'ci', '--ignore-scripts', '--no-audit', '--no-fund', cwd=modules)

    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir()
    esptool = modules / 'node_modules/esptool-js'
    shutil.copy(esptool / 'bundle.js', folder / 'esptool.js')
    (folder / 'licenses.txt').write_text('\n\n'.join(f'{name}, in esptool.js\n\n{next((modules / "node_modules" / name).glob("LICENSE*")).read_text()}'
                                                    for name in ('esptool-js', 'pako', 'atob-lite')))
    for name in page_files:
        shutil.copy(here / name, folder)
    for size in (192, 512):
        shutil.copy(repo / f'admin/offline/icon-{size}.png', folder)
    run('cmake', f'-DOUT={folder}', '-DNAME=tet-flasher', '-P', repo / 'admin/offline/keep.cmake')
    return folder


def admin_page(builds, jobs):
    """The admin page that needs no service (docs/admin-internals.md), built as WebAssembly into a folder of builds, for admin/
    beside the flasher: its link to the flasher leads to ../, and its service worker, in admin/, keeps admin/ only."""
    if not shutil.which('emcmake'):
        raise Refused('emcmake is not on PATH: the admin page is built with Emscripten; activate the emsdk')
    folder = builds / 'admin-wasm'
    run('emcmake', 'cmake', '-S', repo / 'admin', '-B', folder, '-DADMIN_FLASHER=../')
    run('cmake', '--build', folder, '-j', jobs)
    return folder / 'static'


def app_page(builds, jobs, admin, studio=None):
    """The app (docs/app.md): Studio's build, the Editor with the simulator, and the admin page that needs no service at admin/ in it,
    for real devices. Its own service worker keeps all of it, and isolates it, which the compiler needs; the admin page in it has none
    of its own, and its link to the flasher leads to ../../. `studio` is a built Studio to take; else it is built here."""
    if studio is None:
        for part in ('ts', 'studio'):
            run('npm', 'ci', '--no-audit', '--no-fund', cwd=repo / part)
        env = dict(os.environ, STUDIO_WASM_BUILD=str(builds / 'studio-wasm'), BUILD_JOBS=str(jobs))
        for script in ('scripts/build-wasm.mjs', 'scripts/build-deployment.mjs'):
            run('node', script, cwd=repo / 'studio', env=env)
        # Its postbuild writes the notices of what the engine is built from, read from the same build folder.
        run('npm', 'run', 'build', cwd=repo / 'studio', env=env)
        studio = repo / 'studio/dist'
    folder = builds / 'app'
    shutil.rmtree(folder, ignore_errors=True)
    shutil.copytree(studio, folder)
    (folder / 'hosted-files.txt').unlink(missing_ok=True)
    shutil.copytree(admin, folder / 'admin')
    (folder / 'admin/sw.js').unlink()
    for path, before, after in ((folder / 'index.html', '<html lang="en">', '<html lang="en" data-keep>'),
                                (folder / 'admin/index.html', 'data-flasher="../"', 'data-flasher="../../"')):
        html = path.read_text()
        if before not in html:
            raise Refused(f'{path.relative_to(folder)} no longer has {before}')
        path.write_text(html.replace(before, after))
    run('cmake', f'-DOUT={folder}', '-DNAME=tet-app', '-DISOLATED=ON', '-P', repo / 'admin/offline/keep.cmake')
    return folder


# Releasing.

def check_tag(tag, root=repo):
    """Refuses a release tag that is not v + devices/VERSION, or whose version the tooling's package.json does not have."""
    version = (root / 'devices/VERSION').read_text().strip()
    tooling = json.loads((root / 'tooling/package.json').read_text())['version']
    if tag != f'v{version}':
        raise Refused(f'the tag {tag} is not v + devices/VERSION ({version}); set the version, commit, and tag that commit')
    if tooling != version:
        raise Refused(f'tooling/package.json has version {tooling}, devices/VERSION {version}; they must be the same')


def deployable(ref, environment, policies):
    """Whether GitHub lets ref (refs/heads/… or refs/tags/…) deploy to an environment with these deployment policies: what
    GET /repos/…/environments/NAME and …/deployment-branch-policies answer. Refs are matched as fnmatch patterns."""
    rule = environment.get('deployment_branch_policy')
    if not rule or not rule.get('custom_branch_policies'):
        return True  # Every ref, or only protected branches, which GitHub itself then checks.

    kind, name = ('tag', ref.removeprefix('refs/tags/')) if ref.startswith('refs/tags/') else ('branch', ref.removeprefix('refs/heads/'))
    return any(policy.get('type', 'branch') == kind and fnmatch.fnmatchcase(name, policy['name'])
               for policy in policies.get('branch_policies', []))


def check(options):
    """Before a release or a publish pushes anything: the tag's version, and that the Pages environment takes the ref, as
    otherwise the firmware branch would be pushed and Pages refuse to deploy it (docs/development.md#releasing)."""
    ref = options.ref or os.environ.get('GITHUB_REF', '')
    if ref.startswith('refs/tags/'):
        check_tag(ref.removeprefix('refs/tags/'))
        print(f'{ref}: the versions are the same')
    repository = os.environ.get('GITHUB_REPOSITORY')
    if not repository:
        print('not on GitHub (no GITHUB_REPOSITORY): the Pages environment is not checked')
        return

    def api(path):
        done = subprocess.run(['gh', 'api', f'repos/{repository}/environments/{options.environment}{path}'], capture_output=True, text=True)
        if done.returncode != 0:
            raise Refused(f'could not read the {options.environment} environment\'s rules: {done.stderr.strip()}')
        return json.loads(done.stdout)

    environment = api('')
    custom = (environment.get('deployment_branch_policy') or {}).get('custom_branch_policies')
    if not deployable(ref, environment, api('/deployment-branch-policies') if custom else {}):
        raise Refused(f'the {options.environment} environment does not let {ref} deploy, so Pages would refuse it after the firmware '
                      f'branch is pushed; add a rule for it in Settings, Environments, {options.environment} (docs/development.md#releasing)')
    print(f'{ref}: the {options.environment} environment lets it deploy')


# Publishing.

def publish(options):
    if options.stages:
        stage = options.stages[0]
    else:
        stage = options.builds / 'stage'
        build(argparse.Namespace(stage=stage, bench=False, dirty=False, branch=options.branch, branch_out=options.branch_out,
                                 builds=options.builds, j=options.j))
    remote, ref = options.remote, f'refs/heads/{options.branch_out}'
    # Releases are tags; a build is named by its branch or tag (GITHUB_REF_NAME), and stays while that is on origin.
    refs = [line.split('\t', 1)[1] for line in git('ls-remote', '--heads', '--tags', remote).splitlines()]
    branches = ','.join(ref.split('/', 2)[2] for ref in refs if not ref.endswith('^{}'))

    for attempt in range(5):
        old = git('ls-remote', remote, ref).split('\t')[0]
        with tempfile.TemporaryDirectory(dir=options.builds) as scratch:
            out = pathlib.Path(scratch) / 'site'
            out.mkdir()
            if old:
                git('fetch', '--depth=1', remote, f'+{ref}:refs/firmware-publish/old')
                archive = subprocess.run(['git', '-C', repo, 'archive', 'refs/firmware-publish/old'], check=True, capture_output=True).stdout
                run('tar', '-x', '-C', out, input=archive)
            site(argparse.Namespace(site=out, stages=[stage], keep=options.keep, main=options.main, branches=branches,
                                    bench=False, builds=options.builds, j=options.j, studio=None))

            # A tree of the folder, by an index of its own: the checkout is not touched.
            work = dict(os.environ, GIT_INDEX_FILE=str(pathlib.Path(scratch) / 'index'), GIT_DIR=git('rev-parse', '--absolute-git-dir'),
                        GIT_WORK_TREE=str(out))
            run('git', 'add', '-A', '.', env=work, cwd=out)
            tree = run('git', 'write-tree', env=work, cwd=out, capture_output=True, text=True).stdout.strip()
            entries = json.loads((stage / 'entries.json').read_text())
            message = f'Firmware of {entries[0]["branch"]} {entries[0]["commit"][:8]}'
            commit = git('commit-tree', tree, '-m', message)  # Alone: old builds stay in no history.
            pushed = subprocess.run(['git', '-C', repo, 'push', f'--force-with-lease={ref}:{old}', remote, f'{commit}:{ref}'])
        if pushed.returncode == 0:
            print(f'Published to {remote} {ref}')
            return
        print(f'Someone else published meanwhile; again ({attempt + 1})')
    raise Refused('could not publish after 5 tries')


def main():
    arguments = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    arguments.add_argument('--builds', type=pathlib.Path, default=repo / 'build/firmware', help='build directories')
    arguments.add_argument('-j', default=str(os.cpu_count() or 2))
    commands = arguments.add_subparsers(dest='command', required=True)

    one = commands.add_parser('build')
    one.add_argument('stage', type=pathlib.Path)
    one.add_argument('--bench', action='store_true', help='little radio power, for the bench; never published')
    one.add_argument('--dirty', action='store_true', help='also with uncommitted changes; never published')
    one.add_argument('--branch', help='by default GITHUB_REF_NAME, else the checked out branch')
    one.add_argument('--branch-out', default='firmware', help=argparse.SUPPRESS)

    one = commands.add_parser('check')
    one.add_argument('ref', nargs='?', help='refs/tags/… or refs/heads/…; by default GITHUB_REF')
    one.add_argument('--environment', default='github-pages')

    for name in ('site', 'publish'):
        one = commands.add_parser(name)
        if name == 'site':
            one.add_argument('site', type=pathlib.Path)
            one.add_argument('stages', type=pathlib.Path, nargs='+')
            one.add_argument('--bench', action='store_true', help='let bench and uncommitted builds in, for trying the page')
            one.add_argument('--branches', help='comma-separated: builds of other branches are dropped')
            one.add_argument('--studio', type=lambda path: pathlib.Path(path).resolve(), help='a built Studio (studio/dist) for the app, rather than building it')
        else:
            one.add_argument('stages', type=pathlib.Path, nargs='*', help='a build\'s STAGE; by default it builds')
            one.add_argument('--remote', default='origin')
            one.add_argument('--branch-out', default='firmware', help='the branch that GitHub Pages serves')
            one.add_argument('--branch', help='the branch to say a build is of')
        one.add_argument('--keep', type=int, default=20, help='how many commits of the main branch stay')
        one.add_argument('--main', default='main')

    options = arguments.parse_args()
    options.builds.mkdir(parents=True, exist_ok=True)
    try:
        {'build': build, 'site': site, 'publish': publish, 'check': check}[options.command](options)
    except Refused as error:
        sys.exit(f'firmware.py: {error}')


if __name__ == '__main__':
    main()
