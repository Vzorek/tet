import assert from "node:assert/strict";
import { test } from "node:test";

// devices/logic2/screen.js, the drawing helper of logic2 device adapters (docs/screens.md): what it draws stays, and
// show() lists the LEDs in wiring order, the 10×10 row by row from the top left.
const helper = new URL("../../../devices/logic2/screen.js", import.meta.url).href;

test("logic2's screen helper maps x, y to the 10×10's wiring and keeps what it drew", async () => {
  const { display, status, show } = await import(helper) as {
    display: { set(x: number, y: number, c: object): void; clear(): void };
    status: { set(i: number, c: object): void; clear(): void };
    show(): string;
  };
  const read = () => JSON.parse(show()) as { status: string; display: string };

  assert.deepEqual(read(), { status: "0".repeat(30), display: "0".repeat(600) });

  display.set(2, 4, { r: 18, g: 171, b: 12 });
  display.set(9, 0, { r: 300, g: -5, b: 1.9 });
  display.set(10, 0, { r: 255, g: 255, b: 255 });
  status.set(4, { r: 0, g: 0, b: 255 });
  status.set(5, { r: 255, g: 0, b: 0 });
  const drawn = read();
  assert.equal(drawn.display.length, 600);
  assert.equal(drawn.display.slice(6 * 42, 6 * 43), "12ab0c");
  assert.equal(drawn.display.slice(6 * 9, 6 * 10), "ff0001");
  assert.equal(drawn.display.replace("12ab0c", "").replace("ff0001", ""), "0".repeat(588));
  assert.equal(drawn.status, "0".repeat(24) + "0000ff");

  // Stays across renders until cleared.
  assert.deepEqual(read(), drawn);
  display.clear();
  status.clear();
  assert.deepEqual(read(), { status: "0".repeat(30), display: "0".repeat(600) });
});
