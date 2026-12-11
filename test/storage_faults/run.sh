#!/usr/bin/env bash
set -euo pipefail

test_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
repo_dir=$(cd "$test_dir/.." && pwd)
chronicler_dir=$(python3 "$repo_dir/scripts/bricks.py" checkout)/chronicler
fault_dir="$test_dir/storage_faults"
build_dir=$(mktemp -d)
trap 'rm -rf -- "$build_dir"' EXIT

compile_flags=(-std=c++20 -O1 -g)
if [[ ${SANITIZE:-0} == 1 ]]; then
    compile_flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie -no-pie)
fi

"${CXX:-c++}" "${compile_flags[@]}" -I "$fault_dir/nor" -I "$chronicler_dir/host_flash" \
    -I "$repo_dir/include" -I "$chronicler_dir/include" \
    "$test_dir/bayou_large_storage_tests.cpp" "$chronicler_dir/chronicler.cpp" \
    -o "$build_dir/partial-nor"

"${CXX:-c++}" "${compile_flags[@]}" -I "$chronicler_dir/host_flash" \
    -I "$repo_dir/include" -I "$chronicler_dir/include" \
    "$fault_dir/root_posix_faults.cpp" -Wl,--wrap=pwrite,--wrap=fsync,--wrap=ftruncate \
    -o "$build_dir/root-posix"

for prefix in 0 1 2 3 4 5 6 7 8 9 10 14 19 24 30 40 56 70 100 200 500 1096 2048 4095 4096; do
    BAYOU_TORN_WRITE="$prefix" BAYOU_TORN_ERASE="$prefix" "$build_dir/partial-nor"
done
printf 'Passed 1,200 flash cut cases.\n'

"$build_dir/root-posix" "$build_dir"
printf 'Passed 105 archive write and sync cases, plus directory sync and truncation checks.\n'
