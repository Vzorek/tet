import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { test } from "node:test";
import { fileURLToPath } from "node:url";
import { formatVersion } from "../analysis/format.js";

const header = fileURLToPath(new URL("../../../include/bricks/tet/format.hpp", import.meta.url));

test("the compiler's format version is the firmware's", async () => {
  const source = await readFile(header, "utf8");
  const found = source.match(/inline constexpr std::uint16_t format_version = (\d+);/);
  assert.ok(found, "format.hpp declares format_version");
  assert.equal(formatVersion, Number(found[1]));
});
