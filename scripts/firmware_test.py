#!/usr/bin/env python3
"""Tests of firmware.py without ESP-IDF: which folders are firmware, what device.json must hold, photos, and index.json's pruning."""
import copy
import pathlib
import sys
import tempfile
import unittest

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


if __name__ == '__main__':
    unittest.main()
