/**
 * The format version of everything a device reads that it did not write itself: the same number as `format_version` in
 * include/bricks/tet/format.hpp, which test/format.test.ts checks. Every package says it, after its magic, and the
 * logic of each class declares it; a device refuses another (docs/storage.md#format-version).
 */
export const formatVersion = 11;
