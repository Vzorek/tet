import { SerialPort } from "serialport";
import { Readable, Writable } from "node:stream";
import { rootOver, DeploymentController } from "../dist/shared.mjs";
export const devices = () => SerialPort.list();
export async function openDevice(
  path,
  log = (s) => process.stderr.write(s + "\n"),
) {
  const port = new SerialPort({ path, baudRate: 115200, autoOpen: false });
  await new Promise((resolve, reject) =>
    port.open((e) => (e ? reject(e) : resolve())),
  );
  const streams = {
    readable: Readable.toWeb(port),
    writable: Writable.toWeb(port),
    close: () =>
      new Promise((resolve, reject) =>
        port.isOpen
          ? port.close((e) => (e ? reject(e) : resolve()))
          : resolve(),
      ),
  };
  try {
    const { default: factory } =
      await import("../dist/web/deployment-core/root.js");
    return new DeploymentController(
      await rootOver(factory, async () => streams, log),
    );
  } catch (e) {
    await streams.close();
    throw e;
  }
}
export async function monitor(path) {
  const port = new SerialPort({ path, baudRate: 115200 });
  port.on("error", (e) => {
    process.stderr.write(e.message + "\n");
    process.exitCode = 1;
  });
  port.on("data", (data) => process.stdout.write(data));
  const close = () => {
    if (port.isOpen) port.close();
  };
  process.once("SIGINT", close);
  process.once("SIGTERM", close);
}
