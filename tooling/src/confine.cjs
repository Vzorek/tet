"use strict";
// Loaded before anything else in the process that builds a game, and in each of its threads: takes away what Node's
// permissions leave to the game's code, which runs there (docs/tet.md#what-a-games-code-can-do).
const { syncBuiltinESMExports } = require("node:module");
const workers = require("node:worker_threads");
const dgram = require("node:dgram");
const dns = require("node:dns");
const net = require("node:net");
const sqlite = require("node:sqlite");
const tls = require("node:tls");

function denied() {
  throw Object.assign(
    new Error("Not allowed while a game is built"),
    { code: "ERR_ACCESS_DENIED" },
  );
}
function deny(object, names) {
  for (const name of names) object[name] = denied;
}
const functions = (object) =>
  Object.getOwnPropertyNames(object).filter(
    (name) =>
      name !== "constructor" &&
      typeof Object.getOwnPropertyDescriptor(object, name).value === "function",
  );

// A thread with options of its own could leave the permissions behind. Z3's need none.
const { Worker } = workers;
function ConfinedWorker(file, options) {
  return new Worker(file, {
    __proto__: null,
    workerData: options?.workerData,
    name: options?.name,
  });
}
ConfinedWorker.prototype = Worker.prototype;
Worker.prototype.constructor = ConfinedWorker;
workers.Worker = ConfinedWorker;

deny(net.Socket.prototype, ["connect"]);
deny(net.Server.prototype, ["listen", "_listen2"]);
deny(net, ["_createServerHandle"]);
// The classes beneath these, which the pipe of process.stdout or a socket for TLS leads to.
void [process.stdout, process.stderr]; // Open first.
for (const pipe of [true, false]) {
  const socket = new tls.TLSSocket(undefined, { pipe });
  deny(socket._handle._parent.constructor.prototype, [
    "bind",
    "bind6",
    "connect",
    "connect6",
    "listen",
    "open",
  ]);
  socket.destroy();
}
deny(dgram.Socket.prototype, functions(dgram.Socket.prototype));
deny(dgram, functions(dgram));
for (const resolver of [dns, dns.promises]) {
  deny(resolver.Resolver.prototype, functions(resolver.Resolver.prototype));
  deny(resolver, functions(resolver));
}
// Databases are files that the permissions do not see.
deny(sqlite, functions(sqlite));
deny(process, ["kill", "_kill", "_debugProcess"]);
syncBuiltinESMExports();
