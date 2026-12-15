import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync } from "node:fs";
import { mkdir, mkdtemp, readFile, readdir, rm, stat, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { appPartitions, imageIdentity, parseChip, types } from "./identify.mjs";

/** The Python that has esptool and pyserial, as ESP-IDF's environment does. */
export const python = process.env.TET_BOARDS_PYTHON ?? "python3";
const tool = () => (process.env.TET_BOARDS_ESPTOOL ? [process.execPath, process.env.TET_BOARDS_ESPTOOL] : [python, "-m", "esptool"]);

/** Runs a program to its end: what it printed; an error with that if it failed. */
export function run(command, args, { ms = 600_000, ...options } = {}) {
  return new Promise((done, failed) => {
    const child = spawn(command, args, { stdio: ["ignore", "pipe", "pipe"], timeout: ms, ...options });
    let output = "";
    for (const stream of [child.stdout, child.stderr]) stream.on("data", (bytes) => (output += bytes));
    child.on("error", failed);
    child.on("close", (code) => (code === 0 ? done(output) : failed(Error(`${args.join(" ")}: ${code ?? "timed out"}\n${output.slice(-2000)}`))));
  });
}

/**
 * esptool on a claimed board, at `path`, or what `path` gives each time, as a board's port can get another number. A chip's own USB needs
 * a reset of its own, which esptool does not see through a lease's path (`usb`).
 */
export class Flash {
  constructor(path, chip, usb, log = () => {}) {
    Object.assign(this, { path, chip, usb, log, baud: usb ? [] : ["--baud", process.env.TET_BOARDS_BAUD ?? "460800"] });
  }

  /** A connection that fails is tried again: not every reset into the loader takes. A copy that differs is not. */
  async #esptool(...args) {
    const before = this.usb ? "usb-reset" : "default-reset", [program, ...rest] = tool();
    this.log(`esptool ${args.join(" ")}`);
    for (let left = args[0] === "verify-flash" ? 0 : 2; ; --left)
      try {
        const path = typeof this.path === "function" ? await this.path() : this.path;
        return await run(program, [...rest, "--chip", this.chip, "--port", path, ...this.baud, "--before", before, "--after", "hard-reset", ...args], { ms: 1_800_000 });
      } catch (error) {
        if (!left) throw error;
        this.log(`again, after: ${error.message.split("\n").at(-1) || error.message}`);
        await new Promise((next) => setTimeout(next, 1000));
      }
  }

  async #read(offset, size) {
    const folder = await mkdtemp(join(tmpdir(), "tet-flash-")), file = join(folder, "part.bin");
    try {
      await this.#esptool("read-flash", `0x${offset.toString(16)}`, `0x${size.toString(16)}`, file);
      return await readFile(file);
    } finally {
      await rm(folder, { recursive: true, force: true });
    }
  }

  /** What the board is and what is on it, by reading only: `{ chip, projects }`. An image that is not of ESP-IDF is a project "?". */
  async probe() {
    const chip = parseChip(await this.#esptool("flash-id")), projects = [];
    for (const { offset } of appPartitions(await this.#read(0x8000, 0xc00))) {
      const head = await this.#read(offset, 0x200);
      if (head.every((byte) => byte === 0xff)) continue;
      projects.push(imageIdentity(head)?.project ?? "?");
    }
    return { chip, projects };
  }

  /** Keeps all of the flash in `folder` and checks the copy against the board: the file, with how to put it back beside it. A copy of this board that is there already stays the one. */
  async save(folder, { mac, flash }) {
    await mkdir(folder, { recursive: true, mode: 0o700 });
    const before = (await readdir(folder)).find((file) => file.startsWith(mac) && file.endsWith(".bin"));
    if (before) return join(folder, before);
    const file = join(folder, `${mac}-${new Date().toISOString().replace(/\W/g, "").slice(0, 15)}.bin`);
    await this.#esptool("read-flash", "0x0", `0x${(flash * 1024 * 1024).toString(16)}`, file);
    assert.equal((await stat(file)).size, flash * 1024 * 1024, "the whole flash was read");
    await this.#esptool("verify-flash", "0x0", file);
    const sum = createHash("sha256").update(await readFile(file)).digest("hex");
    await writeFile(file + ".txt", `${this.chip} ${mac} ${flash} MB sha256 ${sum}\nesptool --chip ${this.chip} --port <path> write-flash 0x0 ${file}\n`);
    return file;
  }

  /** Erases all and writes the bench build of `type` in `build`, unless the board has it already. */
  async write(build, type) {
    const args = await benchBuild(build, type);
    const files = args.slice(6);
    if (await this.#esptool("verify-flash", ...args.slice(0, 6), ...files).then(() => true, () => false)) return;
    await this.#esptool("erase-flash");
    await this.#esptool("write-flash", ...args);
  }
}

/** The power of a bench build, CONFIG_ESP_PHY_MAX_WIFI_TX_POWER in dBm (devices/common/bench.defaults), and what its radio then says. */
export const benchPower = 10, benchRadio = 2;

/** The arguments of `write-flash` for the build folder of `type`, refusing one that is not the bench's, or is another type's. */
export async function benchBuild(build, type) {
  assert.ok(existsSync(join(build, "flasher_args.json")), `${build}: no firmware of ${type} there`);
  const config = await readFile(join(build, "sdkconfig"), "utf8"), power = /^CONFIG_ESP_PHY_MAX_WIFI_TX_POWER=(\d+)/m.exec(config)?.[1];
  assert.ok(power && Number(power) <= benchPower, `${build}: built for ${power ?? "unknown"} dBm, not for the bench (-DTET_BENCH=ON)`);
  const { flash_files, flash_settings, app } = JSON.parse(await readFile(join(build, "flasher_args.json"), "utf8"));
  const image = imageIdentity(await readFile(join(build, app.file)));
  assert.equal(image?.project, type, `${build}: the image is of ${image?.project ?? "nothing known"}`);
  assert.equal(image.chip, types[type].chip, `${build}: the image is for ${image.chip}`);
  return ["--flash-mode", flash_settings.flash_mode, "--flash-freq", flash_settings.flash_freq, "--flash-size", flash_settings.flash_size,
    ...Object.entries(flash_files).flatMap(([offset, file]) => [offset, join(build, file)])];
}

/** Which USB the build of `type` in `build` has its console at: "usb", the chip's own, or "uart"; undefined without a build. */
export const consoleOf = async (build) => {
  const config = await readFile(join(build, "sdkconfig"), "utf8").catch(() => null);
  return config === null ? undefined : /^CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y/m.test(config) ? "usb" : /^CONFIG_ESP_CONSOLE_UART_DEFAULT=y/m.test(config) ? "uart" : undefined;
};

/** The types with a build in `folder`. */
export const builds = async (folder) => (folder && existsSync(folder) ? (await readdir(folder)).filter((type) => type in types) : []);
