# Session readiness at the largest population

One 100-device simulation (seed 139) exercised the admission check independently of the sweep. The first pilot in `acquisition-139` recorded the root-side owner number alone. The repeat in `acquisition-139-final` used binary SHA-256 `262dea3a20d2efb9561e6b9e2c66461a15a9484b721527884039e0c239bcc72c` and recorded admission in both the root's register and each participant's register. It used the real ns-3 backend with the extra PHY observer off. The sweep records readiness again for every run.

At 20,000 ms, all 99 players and the root were loaded, active, had ten team points and had matching admission presence at both ends. See `acquisition-139-final/acquisition.csv`. The process then completed a 12 s idle workload and 10 s drain after 10 s of flag-pick and layout warm-up. This diagnostic is outside the main workload estimates.

Run from the Tet root using a fresh output directory:

```sh
build/network-eval/tet_network_eval \
  --packages build/network-eval/packages --out /tmp/tet-acquisition-139 \
  --scenario scale --layout dense --policy adaptive --load idle \
  --devices 100 --duration-s 12 --seed 139 --observer off
```

The historical control check compiled the extracted flag-race fixture on the Bricks pin and ran `flag_race_schwi_tests <packages> scenarios`. The existing scenario assertions passed. That check uses the historical test backend and supplies no network-performance observations.
