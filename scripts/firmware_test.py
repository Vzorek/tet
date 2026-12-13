#!/usr/bin/env python3
"""Tests of firmware.py without ESP-IDF: which folders are firmware, what device.json must hold, photos, index.json's pruning,
what the site holds: the flasher's page, the app at app/, the admin page at admin/, the firmware; a firmware's notices, and
what a release is checked for."""
import argparse
import copy
import json
import pathlib
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import firmware  # noqa: E402

meta = '{"name": {"en": "Thing", "cs": "Věc"}, "description": {"en": "a thing", "cs": "věc"}, "chip": "esp32c3", "root": ["partial"], "photos": %s}'


def entry(device, branch, commit, date, photos=()):
    return {'device': device, 'name': {'en': device, 'cs': device}, 'description': {'en': '', 'cs': ''}, 'chip': 'esp32c3',
            'flash': {'size': '4MB', 'mode': 'dio', 'freq': '80m'}, 'psram': False, 'commit': commit, 'branch': branch,
            'version': '0.1.0', 'bricks': 'b' * 40, 'date': date, 'power': 'field', 'photos': list(photos),
            'parts': [{'offset': 0, 'path': 'files/a.bin', 'size': 4, 'sha256': '0' * 64, 'md5': '0' * 32}]}


class Devices(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.scratch.name)
        (self.root / 'devices/common').mkdir(parents=True)  # Not a firmware: no CMakeLists.txt, no main/.

    def tearDown(self):
        self.scratch.cleanup()

    def device(self, name, photos='[]', described=True):
        folder = self.root / 'devices' / name
        (folder / 'main').mkdir(parents=True)
        (folder / 'CMakeLists.txt').write_text('')
        (folder / 'sdkconfig.defaults').write_text('CONFIG_IDF_TARGET="esp32c3"\n')
        if described:
            (folder / 'device.json').write_text(meta % photos)
        return folder

    def test_every_firmware_folder_is_found(self):
        self.device('a')
        self.device('b')
        self.assertEqual([d['device'] for d in firmware.devices(self.root)], ['a', 'b'])

    def test_a_folder_without_device_json_is_refused(self):
        self.device('a')
        self.device('bare', described=False)
        with self.assertRaisesRegex(firmware.Refused, r'bare: devices/bare/device.json is missing'):
            firmware.devices(self.root)

    def test_its_chip_is_its_target(self):
        folder = self.device('a')
        (folder / 'sdkconfig.defaults').write_text('CONFIG_IDF_TARGET="esp32s3"\n')
        with self.assertRaisesRegex(firmware.Refused, 'says chip esp32c3, sdkconfig.defaults esp32s3'):
            firmware.devices(self.root)

    def test_its_roots_are_listed(self):
        folder = self.device('a')
        self.assertEqual(firmware.devices(self.root)[0]['root'], ['partial'])
        (folder / 'device.json').write_text((meta % '[]').replace('["partial"]', '["full"]'))
        with self.assertRaisesRegex(firmware.Refused, 'a: device.json "root" must list'):
            firmware.devices(self.root)

    def test_photos_are_listed(self):
        folder = self.device('a', '["photos/front.webp", "photos/back.jpg"]')
        (folder / 'photos').mkdir()
        (folder / 'photos/front.webp').write_bytes(b'RIFF')
        (folder / 'photos/back.jpg').write_bytes(b'\xff\xd8')
        self.assertEqual(firmware.devices(self.root)[0]['photos'], ['photos/front.webp', 'photos/back.jpg'])

    def test_a_big_photo_is_refused(self):
        folder = self.device('a', '["photos/big.png"]')
        (folder / 'photos').mkdir()
        (folder / 'photos/big.png').write_bytes(bytes(firmware.photo_limit + 1))
        with self.assertRaisesRegex(firmware.Refused, r'a: photo photos/big.png has 201 KB, more than 200 KB'):
            firmware.devices(self.root)

    def test_a_type_is_tested_unless_it_says_not(self):
        folder = self.device('a')
        self.assertTrue(firmware.devices(self.root)[0]['tested'])
        (folder / 'device.json').write_text((meta % '[]').replace('"photos"', '"tested": false, "photos"'))
        self.assertFalse(firmware.devices(self.root)[0]['tested'])
        (folder / 'device.json').write_text((meta % '[]').replace('"photos"', '"tested": "no", "photos"'))
        with self.assertRaisesRegex(firmware.Refused, '"tested" must be true or false'):
            firmware.devices(self.root)

    def test_a_missing_or_odd_photo_is_refused(self):
        folder = self.device('a', '["photos/none.webp"]')
        with self.assertRaisesRegex(firmware.Refused, 'not in devices/a'):
            firmware.devices(self.root)
        (folder / 'device.json').write_text(meta % '["photo.gif"]')
        (folder / 'photo.gif').write_bytes(b'GIF')
        with self.assertRaisesRegex(firmware.Refused, 'WebP, JPEG or PNG'):
            firmware.devices(self.root)


class Index(unittest.TestCase):
    def test_main_keeps_its_newest_commits_other_branches_their_newest(self):
        old = {'schema': 1, 'builds': [entry('a', 'main', f'{i:040x}', f'2026-12-{i:02}T00:00:00Z') for i in range(1, 5)]
               + [entry('a', 'feat', 'f' * 40, '2026-12-01T00:00:00Z')]}
        new = [entry('a', 'main', 'e' * 40, '2026-12-10T00:00:00Z'), entry('b', 'main', 'e' * 40, '2026-12-10T00:00:00Z'),
               entry('a', 'feat', 'd' * 40, '2026-12-09T00:00:00Z')]
        index = firmware.merge(old, new, keep=3)
        firmware.check_index(index)
        self.assertEqual([(b['branch'], b['commit'][:1], b['device']) for b in index['builds']],
                         [('main', 'e', 'b'), ('main', 'e', 'a'), ('feat', 'd', 'a'), ('main', '0', 'a'), ('main', '0', 'a')])
        self.assertEqual([b['commit'][-1] for b in index['builds'] if b['commit'][0] == '0'], ['4', '3'])

    def test_branches_that_are_gone_are_dropped_and_a_rebuild_replaces(self):
        old = {'schema': 1, 'builds': [entry('a', 'gone', 'f' * 40, '2026-12-01T00:00:00Z'), entry('a', 'main', 'e' * 40, '2026-12-01T00:00:00Z')]}
        index = firmware.merge(old, [entry('a', 'main', 'e' * 40, '2026-12-02T00:00:00Z')], keep=20, branches={'main'})
        self.assertEqual([(b['branch'], b['date']) for b in index['builds']], [('main', '2026-12-02T00:00:00Z')])

    def test_each_release_tag_keeps_its_build(self):
        old = {'schema': 1, 'builds': [entry('a', 'v0.1.0', 'f' * 40, '2026-12-01T00:00:00Z')]}
        index = firmware.merge(old, [entry('a', 'v0.2.0', 'e' * 40, '2026-12-02T00:00:00Z')], keep=20,
                               branches={'main', 'v0.1.0', 'v0.2.0'})
        self.assertEqual([b['branch'] for b in index['builds']], ['v0.2.0', 'v0.1.0'])

    def test_photos_are_in_the_index(self):
        index = firmware.merge({}, [entry('a', 'main', 'e' * 40, '2026-12-02T00:00:00Z', ['files/0123.webp'])], keep=20)
        firmware.check_index(index)
        self.assertEqual(index['builds'][0]['photos'], ['files/0123.webp'])

    def test_a_wrong_index_is_refused(self):
        good = firmware.merge({}, [entry('a', 'main', 'e' * 40, '2026-12-02T00:00:00Z')], keep=20)
        for change in (lambda i: i.update(schema=2), lambda i: i['builds'][0].pop('bricks'),
                       lambda i: i['builds'][0]['parts'][0].update(sha256='x'), lambda i: i['builds'][0].update(chip='z80'),
                       lambda i: i['builds'][0]['flash'].pop('mode')):
            bad = copy.deepcopy(good)
            change(bad)
            with self.assertRaises(firmware.Refused):
                firmware.check_index(bad)


lock = """dependencies:
  chronicler:
    component_hash: 0
    source:
      git: https://github.com/haberturdeur/bricks.git
      path: chronicler
      type: git
    version: 51d6c763948129d4bb51a6a934ccfe9adeab062b
  espressif/esp_lcd_touch:
    dependencies:
    - name: idf
      registry_url: https://components.espressif.com
      version: '>=4.4.2'
    source:
      registry_url: https://components.espressif.com
      type: service
    version: 1.2.1
  idf:
    source:
      type: idf
    version: 6.1.0
  joltwallet/littlefs:
    source:
      registry_url: https://components.espressif.com/
      type: service
    version: 1.23.4
"""


class Notices(unittest.TestCase):
    def test_every_component_fetched_source_esp_idf_and_own_licence_is_named(self):
        with tempfile.TemporaryDirectory() as scratch:
            root = pathlib.Path(scratch)
            folder, build, idf = root / 'devices/box', root / 'build', root / 'idf'
            (folder / 'managed_components/joltwallet__littlefs').mkdir(parents=True)
            (folder / 'managed_components/joltwallet__littlefs/LICENSE').write_text('MIT littlefs')
            (folder / 'managed_components/chronicler').mkdir()
            (folder / 'dependencies.lock').write_text(lock)
            (folder / 'main/fonts').mkdir(parents=True)
            (folder / 'main/fonts/LICENSES.md').write_text('# Font licences')
            (folder / 'main/fonts/LICENSE-OFL-1.1.txt').write_text('SIL OPEN FONT LICENSE')
            (build / '_deps/mquickjs-src').mkdir(parents=True)
            (build / '_deps/mquickjs-src/LICENSE').write_text('MIT mquickjs')
            (idf / 'docs/en').mkdir(parents=True)
            (idf / 'LICENSE').write_text('Apache esp-idf')
            (idf / 'docs/en/COPYRIGHT.rst').write_text('lwIP, mbedTLS')
            text = firmware.notices(folder, build, idf)
        for words in ('Tet firmware of box', 'GNU General Public License', 'ESP-IDF 6.1.0', 'Apache esp-idf', 'lwIP, mbedTLS',
                      'joltwallet/littlefs 1.23.4', 'MIT littlefs', 'espressif/esp_lcd_touch 1.2.1',
                      'https://components.espressif.com/components/espressif/esp_lcd_touch',
                      'https://github.com/haberturdeur/bricks.git: chronicler 51d6c763', 'Copyright (c) 2025 Tomáš Rohlínek',
                      'mquickjs', 'MIT mquickjs', 'main/fonts/LICENSES.md', 'SIL OPEN FONT LICENSE'):
            self.assertIn(words, text)


class Release(unittest.TestCase):
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.scratch.name)
        (self.root / 'devices').mkdir()
        (self.root / 'tooling').mkdir()
        self.versions('0.1.0', '0.1.0')

    def tearDown(self):
        self.scratch.cleanup()

    def versions(self, firmware_version, tooling):
        (self.root / 'devices/VERSION').write_text(firmware_version + '\n')
        (self.root / 'tooling/package.json').write_text(json.dumps({'version': tooling}))

    def test_the_tag_is_v_and_the_version_everywhere(self):
        firmware.check_tag('v0.1.0', self.root)
        with self.assertRaisesRegex(firmware.Refused, r'the tag v0.2.0 is not v \+ devices/VERSION \(0.1.0\)'):
            firmware.check_tag('v0.2.0', self.root)
        self.versions('0.1.0', '0.0.9')
        with self.assertRaisesRegex(firmware.Refused, 'tooling/package.json has version 0.0.9'):
            firmware.check_tag('v0.1.0', self.root)

    def test_pages_takes_only_the_refs_its_environment_lets_deploy(self):
        custom = {'deployment_branch_policy': {'protected_branches': False, 'custom_branch_policies': True}}
        policies = {'branch_policies': [{'name': 'main', 'type': 'branch'}, {'name': 'gh-pages', 'type': 'branch'}]}
        self.assertTrue(firmware.deployable('refs/heads/main', custom, policies))
        self.assertFalse(firmware.deployable('refs/tags/v0.1.0', custom, policies))
        self.assertFalse(firmware.deployable('refs/heads/feat', custom, policies))
        policies['branch_policies'].append({'name': 'v*', 'type': 'tag'})
        self.assertTrue(firmware.deployable('refs/tags/v0.1.0', custom, policies))
        self.assertFalse(firmware.deployable('refs/heads/v0.1.0', custom, policies))
        self.assertTrue(firmware.deployable('refs/tags/v0.1.0', {'deployment_branch_policy': None}, {}))


class Site(unittest.TestCase):
    """site with stand-ins for the pages, which need npm and Emscripten: page, admin_page and app_page are checked by flasher/test/page.mjs."""
    def setUp(self):
        self.scratch = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.scratch.name)
        self.stage = self.root / 'stage'
        (self.stage / 'files').mkdir(parents=True)
        (self.stage / 'files/a.bin').write_bytes(b'abcd')
        (self.stage / 'entries.json').write_text(json.dumps([entry('a', 'main', 'e' * 40, '2026-12-02T00:00:00Z')]))
        self.out = self.root / 'site'

    def tearDown(self):
        self.scratch.cleanup()

    def folder(self, name, files):
        folder = self.root / 'builds' / name
        folder.mkdir(parents=True, exist_ok=True)
        for file, text in files.items():
            (folder / file).write_text(text)
        return folder

    def site(self, admin=None):
        flasher = self.folder('page', {'index.html': 'flasher', 'sw.js': "'index.html'"})
        admin = admin or (lambda builds, jobs: self.folder('admin-wasm/static', {'index.html': 'admin', 'core.wasm': '', 'sw.js': "'index.html'"}))
        app = lambda builds, jobs, admin, studio: self.folder('app', {'index.html': 'app', 'sw.js': "'index.html'"})
        with mock.patch.object(firmware, 'page', lambda builds: flasher), mock.patch.object(firmware, 'admin_page', admin), \
                mock.patch.object(firmware, 'app_page', app):
            firmware.site(argparse.Namespace(site=self.out, stages=[self.stage], keep=20, main='main', branches=None, bench=False,
                                             builds=self.root / 'builds', j='2', studio=None))

    def test_the_site_has_the_flasher_the_admin_page_and_the_firmware(self):
        self.site()
        self.assertEqual((self.out / 'index.html').read_text(), 'flasher')
        self.assertEqual((self.out / 'admin/index.html').read_text(), 'admin')
        self.assertTrue((self.out / 'admin/core.wasm').is_file() and (self.out / 'admin/sw.js').is_file())
        self.assertEqual((self.out / 'app/index.html').read_text(), 'app')
        self.assertEqual([b['device'] for b in json.loads((self.out / 'firmware/index.json').read_text())['builds']], ['a'])
        self.assertTrue((self.out / 'firmware/files/a.bin').is_file() and (self.out / '.nojekyll').is_file())

    def test_a_builds_notices_are_published_with_it(self):
        (self.stage / 'files/n.txt').write_text('notices')
        (self.stage / 'entries.json').write_text(json.dumps([{**entry('a', 'main', 'e' * 40, '2026-12-02T00:00:00Z'),
                                                              'notices': 'files/n.txt', 'tested': False}]))
        self.site()
        self.assertEqual((self.out / 'firmware/files/n.txt').read_text(), 'notices')
        self.assertFalse(json.loads((self.out / 'firmware/index.json').read_text())['builds'][0]['tested'])

    def test_nothing_of_an_earlier_admin_page_stays(self):
        self.site()
        (self.out / 'admin/old.js').write_text('')
        self.site()
        self.assertFalse((self.out / 'admin/old.js').exists())

    def test_a_page_that_does_not_build_leaves_the_pages_as_they_were(self):
        self.site()
        def broken(builds, jobs):
            raise firmware.Refused('emcmake is not on PATH')
        with self.assertRaisesRegex(firmware.Refused, 'emcmake'):
            self.site(broken)
        self.assertEqual((self.out / 'admin/index.html').read_text(), 'admin')

    @unittest.skipUnless(shutil.which('cmake'), 'needs cmake')
    def test_the_app_is_studio_with_the_admin_page_in_it_kept_and_isolated(self):
        studio = self.folder('studio', {'index.html': '<html lang="en"><body>', 'hosted-files.txt': ''})
        (studio / 'assets').mkdir()
        (studio / 'assets/main.js').write_text('')
        admin = self.folder('admin-wasm/static', {'index.html': '<html lang="en" data-offline data-flasher="../">', 'core.wasm': '', 'sw.js': ''})
        app = firmware.app_page(self.root / 'builds', '2', admin, studio)
        self.assertIn('data-keep', (app / 'index.html').read_text())
        self.assertIn('data-flasher="../../"', (app / 'admin/index.html').read_text())
        self.assertFalse((app / 'admin/sw.js').exists() or (app / 'hosted-files.txt').exists())
        worker = (app / 'sw.js').read_text()
        self.assertIn('isolated = true', worker)
        for name in ('index.html', 'assets/main.js', 'admin/core.wasm', 'admin/index.html'):
            self.assertIn(f"'{name}': '", worker)

    def test_without_emscripten_the_admin_page_is_refused(self):
        with mock.patch.object(firmware.shutil, 'which', lambda name: None):
            with self.assertRaisesRegex(firmware.Refused, 'emcmake is not on PATH'):
                firmware.admin_page(self.root, '2')


if __name__ == '__main__':
    unittest.main()
