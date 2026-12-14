# Compiler

How a game is checked and built: from `game.ts` to the package that devices play. What its messages mean is in [Errors and limits](errors.md).

Studio and [`tet`](tet.md) run it for you. From this repository:

```sh
npm ci --prefix ts
npm run compile --prefix ts
node ts/dist/analysis/game-build-cli.js --project ts/games/ghostbuster/tsconfig.json --out-dir out
```

`out/package.bin` is the game, `out/names.txt` the names of its values, and `out/setup-<number>.json` each of its setups, when its `tsconfig.json` includes them.

## Steps

It is in `ts/analysis/`; `compileGame` in `game-compiler.ts` does all after the types, in Node and in the browser.

1. **Types.** TypeScript checks the project against `ts/games/authoring.d.ts`, which is the whole game language.
2. **Run.** The program is run once (`definition.ts`), with a library that notes each call, such as `player.on(...)`, instead of doing it (`authoring.ts`). So a game may use loops and functions to declare its rules. Before it runs, `refuseRuntimeConditions` refuses each `if`, `&&`, `!`, comparison and the like on a value typed as a field, test or action: the run would take one way, whatever the game's state. A condition on a value the types do not show (`any`, `unknown`, `object`, a type parameter) is wrapped (`closures.ts`), and the run refuses it if it holds a noted value; so does a noted value's conversion to a number or string, and `Boolean` called with one. It sees nothing of the computer it runs on, and must finish: see [running the definition](#running-the-definition).
3. **Read.** `device-class.ts` reads the notes and makes a `GameModel` (`game-model.ts`) of each class: its fields, and its events with their conditions and actions. Most refusals come from here. It also decides whether the game needs a full root. Each refusal is a thrown `InvalidDefinition`; `Refusals` (`game-model.ts`) catches it around each class, field, rule and transaction part, keeps it, and goes on with the next, and the reading stops between stages (classes, fields, rules, transactions) that refused something, so that [all errors of a step](errors.md) are reported.
4. **Prove.** The solver Z3 tries to prove things of each event (`scoped-verification.ts`): that a test is always true, that an event is sent at most once.
5. **Measure.** Limits of devices (`device-limits.ts`), of one radio message (`partial-frames.ts`), of the timeline (`timeline-budget.ts`), of the journal for ticks under a second apart (`tick-cost.ts`), of a card (`card-layout.ts`); what can never happen, such as an event no device adapter fires, and fields nothing reads (`reachability.ts`); and each class is loaded into a device's JavaScript engine and rendered once there: in Studio, by `tet`, and by the command above when Studio's simulator is built (or named in `TET_ENGINE`). Without the engine, a warning says that whether the classes fit was not checked.
6. **Write.** Rules become JavaScript for mQuickJS (`runtime-game.ts`), screens are bundled (`adapter-core.ts`), and all goes into a [package](storage.md#game) (`runtime-package.ts`), which starts with the [format version](storage.md#format-version) of this Tet (`format.ts`). The build says what takes its bytes: see [package size](#package-size).
7. **Setups.** Each `createSetup` of the project's [setup files](setups.md), which run with the game in step 2, is checked with its `setParams` and link calls against the package's setup values and classes, and becomes `setup-<number>.json` (`setup-file.ts`).

NOTE: building a game runs its code on your computer.

## Running the definition

The definition runs in the build's own JavaScript, Node's or Studio's worker (`runDefinition` in `definition.ts`), against parameters that shadow what differs between computers and runs (`deterministicGlobals`), so that a game builds to the same bytes everywhere:

- `Math` has no `random`; `Date` has no current time (`Date.now()`, `new Date()`, `Date()`), reads a date from its parts or a number in UTC whatever the computer's time zone, and refuses a date from a string or `Date.parse`, which read the time zone.
- `process`, `require`, `Buffer`, `navigator`, `location`, `self`, `window`, `global`, `performance`, `crypto`, `Intl` and `fetch` throw on use, and `globalThis` has only the language's own globals.
- A number's, an array's and a string's methods that read the computer's language (`toLocaleString`, `localeCompare`, `toLocaleUpperCase`, `toLocaleLowerCase`) throw while it runs (`localeFree`).

Each is a `GAME1003` at the code that used it. Code made of a string (`Function`, `eval`) still reaches the real globals: the shadows keep honest code reproducible, they are no sandbox.

It must finish: every loop of the project's code counts its passes (`rewriteClosures` in `closures.ts` adds the count), and past 10,000,000 together (`maxLoopPasses`) the build stops it with a `GAME1003` at the loop that went on, and the calls that led to it. Passes are counted rather than time measured so that whether a definition builds does not depend on the computer's speed; a definition that catches the error is stopped all the same. A recursion without end is JavaScript's own stack overflow, reported where it is thrown.

## Messages

Each message points at the game's code. An error inside a helper of the definition, a function that a rule's declaration calls, points at the helper's line, and below it at each call that led there, innermost first, as `Called from here.` (the diagnostic's related information): `game-build-cli.js` prints them indented (`formatDiagnostic` in `project.ts`), `tet` gives them as `related`, and Studio lists each below its error, a click opening it (`renderBuildDiagnostics` in `studio/src/diagnostics.ts`).

## Package size

A device caches a package of at most 64 KiB (`maxPackageSize`). After each build, `game-build-cli.js` prints the package's size against it, then what takes it, largest first: each class's logic, each device adapter by class and device type, the invariants, and the rest, its tables and names (`formatSizes` in `package-size.ts`). `tet` gives the same as `sizes` in its JSON, and Studio shows it under the build's result. Past 64 KiB, the build's `GAME1005` points at `definePackage` and lists the same parts, so that the author sees what to cut.

## JavaScript in games

Screens and `run()` are the game's own code. They are bundled with what they import from the project, and changed to the old JavaScript that mQuickJS knows. In `run()`, `callbacks.ts` refuses what would differ between devices, such as `Math.random` or `Date`.

A `run()` says in its parameters which parts of the state it uses, `({ local, inputs }) => ...`; the build reads only that, and nothing is proved of what is inside.

## In the browser

Studio's worker calls `buildBrowserGame` (`browser-game.ts`) with the project's files, TypeScript's library, and WebAssembly builds of esbuild and Z3. Z3 needs a page with the headers `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`, which the local servers send.

Studio then plays the package on the runtime itself, built as WebAssembly from `simulator/`, with Schwi as the radio.

## The command

`game-build-cli.js --project <tsconfig.json> --out-dir <folder>`, and

- **`--name`**, **`--revision`**: of the package; else the folder's name and 1. `game.build.json` is not read.
- **`--proof-limit <n>`**: how much work Z3 may do; 0 for none.
- **`--adapter <class>:<device type>=<file>`**: a screen from elsewhere.

It prints each class's state layout, then the messages, each with the places it relates to and the link to its code's section of [Errors and limits](errors.md#messages), then one line for each warning that a [`tet-ignore`](errors.md#ignoring-a-warning) comment quieted. `game-diagnostics.ts` lists the codes, links them, and reads those comments.

## The same bytes

A game gives the same package on every computer. `test/fixtures/game-build-hashes.txt` has the hash of each example; a change of the compiler that changes them must change the file.

A change of the package's format, or of the JavaScript's interface with the runtime, bumps the format version, in
`ts/analysis/format.ts` and `include/bricks/tet/format.hpp` together, so that no device runs a game it cannot read
([format version](storage.md#format-version)).

## See

- [Development](development.md): its tests.
- [Storage](storage.md#game): the package.
- [Architecture](architecture.md): what plays it.
