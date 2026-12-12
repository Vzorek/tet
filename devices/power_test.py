#!/usr/bin/env python3
"""The radio power of the firmwares, without ESP-IDF (docs/devices.md#radio-power): a plain build is for games, at 20 dBm; the
bench's low power comes only with -DTET_BENCH=ON; and the bench scripts flash only bench builds."""
import pathlib
import re
import sys
import tempfile
import types

devices = pathlib.Path(__file__).resolve().parent
sys.modules.setdefault('serial', types.ModuleType('serial'))  # bench.py talks to boards with pyserial; not needed here.
sys.path.insert(0, str(devices))
import bench  # noqa: E402


def power(path):
    found = re.findall(r'^CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=(\d+)', path.read_text(), re.M)
    return int(found[-1]) if found else None


def check(ok, what):
    if not ok:
        sys.exit(f'FAIL {what}')


folders = [folder for folder in devices.iterdir() if (folder / 'CMakeLists.txt').exists() and (folder / 'main').is_dir()]
check(folders, 'device folders')

for folder in folders:
    check(power(folder / 'sdkconfig.defaults') == 20, f'{folder.name}: sdkconfig.defaults is for games, 20 dBm')
    cmake = (folder / 'CMakeLists.txt').read_text()
    check('common/power.cmake' in cmake and 'tet_check_radio_power()' in cmake,
          f'{folder.name}: CMakeLists.txt chooses the power with common/power.cmake')

check(power(devices / 'common/bench.defaults') == bench.bench_build_power, 'bench.defaults is the bench\'s 10 dBm')
check('"${CMAKE_BINARY_DIR}/sdkconfig"' in (devices / 'common/power.cmake').read_text(), 'the sdkconfig is the build\'s')

with tempfile.TemporaryDirectory() as directory:
    config = pathlib.Path(directory, 'sdkconfig')

    try:
        bench.check_bench_build(directory)
        check(False, 'a build without sdkconfig is refused')
    except bench.BoardError:
        pass

    config.write_text('CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=20\n')

    try:
        bench.check_bench_build(directory)
        check(False, 'the bench refuses a build for games')
    except bench.BoardError:
        pass

    config.write_text('CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=10\n')
    bench.check_bench_build(directory)

print('radio power: games by default, the bench by choice')
