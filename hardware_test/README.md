# Four-board hardware test

`run_hardware.py` flashes and exercises the actual Tet JS Engine/Runner/mJaculus,
Chronicler, and Disnet Flood over ESP-NOW channel 6. It requires Python with
pyserial and esptool. Claim four ESP32-C3 boards together through benchd first.
Use only paths returned by that current claim, renew while needed, and release
in the caller's cleanup. The script does not acquire or release leases itself.

From the repository root, with the current claim's environment variables set:

```sh
$HOME/.espressif/python_env/idf6.1_py3.14_env/bin/python \
  tet/hardware_test/run_hardware.py \
  --north "$LAB_NORTH_CONSOLE" --south "$LAB_SOUTH_CONSOLE" \
  --west "$LAB_WEST_CONSOLE" --entrance "$LAB_ENTRANCE_CONSOLE" \
  --isolate-existing --evidence tet/hardware_test/evidence/NEW-RUN
```

Use a new evidence directory each time. `--isolate-existing` requires Tet firmware
on all boards and checks isolation acknowledgments before any erasure, preventing
old peers from gossiping state back into newly erased journals. Omit it for a
first installation when no board is running this game. If the sandbox hides the
current lease paths on first access, escalate this device command. Never reuse
paths from evidence manifests after their lease ends.

Defaults are `--firmware /tmp/tet-firmware` and
`--build /tmp/tet-hardware-build`. Required role images are `north.bin`,
`south-station.bin`, `west-station.bin`, and `entrance.bin`. The runner verifies
embedded identities/configuration strings and records SHA-256 hashes, then checks
runtime identities. It erases tet_log at 0x290000 for 0x80000 bytes and flashes
bootloader at 0, partition table at 0x8000, and role application at 0x10000,
with 4 MB flash size. Existing game state on those claimed boards is destroyed.

The assertions cover empty startup, north/south radio propagation while locked,
entrance isolation during west input, rejoin/unlock, checkpoint plus a meaningful
west-event suffix, duplicate gossip without log growth, and complete-checkpoint
reboot recovery. All peers are isolated during each recovery assertion so radio
repair cannot hide a persistence failure. Isolation uses the firmware's `d`/`g`
packet gate, not RF shielding; reboot uses `esp_restart`, not power removal.

Evidence includes `manifest.json`, `transcript.txt`, and `checks.json`. Exit zero
and `ALL TESTS PASSED` are required for a successful complete run. Empty or partial
checks from an interrupted run are not a passing result.

Each image embeds the button-door package and is built for one role (`TET_ROLE`,
see `roles` in `main/main.cpp`) until devices load their role from a setup. The
writer identity is the board's MAC. To rebuild each role under bash:

```sh
export IDF_COMPONENT_MANAGER=0
export IDF_PATH=$HOME/.asdf/installs/esp-idf/6.1
source "$IDF_PATH/export.sh"
node tet/ts/build.mjs tet/design/lvars/button-door/manifest.json /tmp/tet-package \
  tet/ts/node_modules game_package
for role in north-station south-station west-station entrance; do
  idf.py -C tet/hardware_test -B /tmp/tet-hardware-build \
    -DTET_PACKAGE_DIR=/tmp/tet-package -DTET_ROLE="$role" \
    -DFETCHCONTENT_SOURCE_DIR_MQUICKJS=/tmp/mquickjs build || break
  filename="$role"
  if [ "$role" = north-station ]; then filename=north; fi
  cp /tmp/tet-hardware-build/tet_hardware_test.bin "/tmp/tet-firmware/$filename.bin"
done
```

The 2026-11-14 session tested the supplied prebuilt images; it did not rebuild them.
See `evidence/RESULTS.md` for the actual outcome and limitations.

For a one-board mQuickJS smoke check, build/flash the `north-station` image using
the current benchd lease's console path. `smoke_mquickjs.py` appends 20 local
inputs without erasing or checkpointing existing journal records, then verifies
the exact sequence and journal replay after reboot:

```sh
python tet/hardware_test/smoke_mquickjs.py --port "$LAB_DUT_CONSOLE" \
  --phase input --evidence /tmp/tet-mquickjs-smoke-NEW
# Call benchd wait_ready for the current lease after the requested reboot.
python tet/hardware_test/smoke_mquickjs.py --port "$LAB_DUT_CONSOLE" \
  --phase recover --evidence /tmp/tet-mquickjs-smoke-NEW
```

Both phases must print `BOARD CHECK PASSED`. Release the lease afterward. This
checks one device's runtime and persistence, not multi-board radio convergence.
