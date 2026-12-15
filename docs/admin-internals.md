# Admin page, inside

How the [admin page](admin.md) works, how to build it, and where it can run. The code is in `admin/`.

```sh
cmake -S admin -B build-admin
cmake --build build-admin -j3
build-admin/admin-service workspace build-admin/web 8787 /dev/ttyACM0
```

## The parts

- **The page** (`web/`): `app.js` the setups and commands, `live.js` the list and the map, and all texts, in English and Czech; `setups.js` how a workspace's setup follows the game's ([setups changed in Prepare](app.md#setups-changed-in-prepare)), and [bundles](setups.md#bundles).
- **The workspace** (`src/core.cpp`): setups with their numbers, maps, and which session on which root was played from what. One command in, one new state out. It holds at most 16 setups and 32 sessions. `delete-session` deletes a session that was never played, and with `runs=1` one that was, with its runs; `delete-setup` deletes a setup that no session was made from. The app deletes its own [test sessions](app.md#build-and-run) so; the page offers only the first.
- **The root's side** (`src/root.cpp`): `RootProxy` turns what the page asks into lines of the [console](console.md), one at a time, and checks the answers.
- **A host**: gives both to the page.

Both cores are C++, native or as WebAssembly.

## The hosts

- **The service** (`admin-service`), on a laptop. The workspace is a folder. Only this computer can open it, at `http://127.0.0.1:8787/`. The root must be plugged in when it starts; unplugged later, it is found again.

  It answers a request only by the rule of [`tet root`](tet.md#tet-root-folder): its `Host` names its port at the address it is bound to (`ADMIN_ADDRESS`, `127.0.0.1` if not set), at the address of this computer that the request came to, at `localhost` when that is a loopback one, or at the computer's name, also with `.local`; an `Origin`, if the page says one, is that `Host`'s (`bricks::admin::trusted` in `src/server.cpp`). The two hosts keep one rule, so that a page that one of them answers the other answers too. Bound to `0.0.0.0`, the service prints its loopback address.

  With `--full-root <port>` in place of the root's port, the service runs a [full root](full-root.md#on-a-computer) itself, and the board at that port, of any type, is only its radio (`ComputerRootConsole` in `src/computer_root.cpp`):

  ```sh
  build-admin/admin-service workspace build-admin/web 8787 --full-root /dev/ttyACM0
  ```

  The root's journal and library are in the workspace's `full-root/`. A thread runs the root and the board's port every 20 ms; the port need not be there when the service starts, and is opened again each second while it is gone. `-DADMIN_COMPUTER_ROOT=OFF` builds the service without it, and without bricks and mJaculus, which it fetches (`cmake/bricks.cmake`).
- **`tet studio` and `tet root`**: the `tet` command, in Node.js ([below](#tet-studio-and-tet-root)).
- **Without a service**: a Wasm build makes `static/`, a folder for any web host, at an `https` address. The workspace is in the browser, and the root at its USB. The page offers every serial port, of any vendor: Espressif's own USB, a WCH bridge or a Logic board's CP2102 (`offline/usb.js`); the organizer picks the root's. After the first visit it works offline.

  ```sh
  emcmake cmake -S admin -B build-admin-wasm
  cmake --build build-admin-wasm -j3
  ```

  `-DADMIN_FLASHER=<address>` gives the page a link to the flasher in its bar (`data-flasher` on the page, which `offline/static.cmake` sets and `web/app.js` reads). `scripts/firmware.py site` builds it so, with `../`, and publishes `static/` at `https://tet.vzorek.com/admin/`, beside the flasher ([the site](flasher.md#the-site)).

- **Android** (`android/`): an app that runs the service on the phone. The root is at the phone's USB; with **Full root** the app runs the root itself, and the board at its USB is the root's radio. [How to build it](../admin/android/README.md).
- **A board** (`esp/`): the service on an ESP32-S3 with an SD card and its own Wi-Fi. [How to build it](../admin/esp/README.md).

Only one program may hold the root's console.

## `tet studio` and `tet root`

`tet studio` serves the admin page at `/admin/` beside Studio, and `tet root` serves it alone (`serve` in `tooling/src/server.mjs`). Both take the game's folder as the workspace, and run the root in their own process (`tooling/src/admin.mjs`):

- **The lock**: `.tet/admin/tet.lock`, held by the one process that serves the folder (`holdFolder`); a second refuses to start ([one `tet` a folder](tet.md#one-tet-a-folder)).
- **The workspace**: `.tet/admin/workspace.bin`, the admin service's format, read and written by the admin's core in WebAssembly (`AdminStore`, `admin_execute`). Each save goes to a new file that then takes the old one's place.
- **The root** (`RootHost`): the device at the USB used as the root, or this computer with it as its gateway, kept in `.tet/admin/root.json`: `{"kind":"board","port":…}` or `{"kind":"computer","port":…}`, the port of the gateway, with the root's `mac` (for this computer, the one derived from its gateway's), the USB `serial` number of its port, `ready`, whether its root has a game made ready, as the root's last status said, whoever asked for it, and `plays`, whether the gateway also plays. While `ready`, only the same device is taken up as the root: one at another port whose serial number or MAC is the same (`#device`). One at its port that says another MAC is not the root, and its port is closed. A board's root is reached through the same proxy as the page without a service uses (`root.js`, `offline/root-link.js`), over the `serialport` package. This computer's root is `ComputerRoot` built to WebAssembly for Node (`admin/src/host_wasm.cpp`, the target `tet_host` of `simulator/CMakeLists.txt`), opened with whether its gateway plays (`computer_open`): a timer feeds it what the gateway's port said and runs it every 20 ms, and opens the port again each second while it is gone. Its files are in `.tet/admin/full-root/`, as the admin service's in `full-root/`, and reach the disk at each pass.
- **The API**: `/api/workspace` and `/api/root` as the admin service's, with the same header and limits, and `/api/host`: `op=device` gives the device at the USB, one at a time (`device`: its `port`, its own MAC, `root`, `gateway`, `plays` and `capability`, or null), how it is used (`use`: `root`, `gateway`, `gateway-play` or null), and whether that may change (`changeable`, false once the root has a game made ready). While the root with a game made ready is gone, `device` and `use` are null and `missing` says which device it waits for: its `kind`, last `port`, `mac` and `serial`. It is the device whose port the root uses while that port is there, read from the root's status; else the first USB serial port that answers `status`, which is asked each time; given `--port`, the one at that port alone ([`tet root`](tet.md#tet-root-folder)). One that says it is the root or a gateway is taken up as such at once. `op=use&as=root|gateway|gateway-play` uses it; a gateway used as the root is told `gateway 0` first, and one used as the other kind of gateway is told its mode by this computer's root. A ready root on this computer is found again by its gateway's MAC, the root's with the local bit flipped back (`rootIdentity`). `op=forget` stops waiting for the root that is gone: `RootHost.forget` deletes `root.json` and closes the root, so the next device is taken up as when none was chosen; while no root is waited for, or the root answers, it is refused with 409. Requests to the root go one at a time, whoever sends them: the page, Studio's deployment panel.

The `serialport` package is loaded only when a USB device is first listed or opened: without its native part, the pages and the workspace still work, and the list of devices and the pick say what is missing.

The root runs in the `tet` process, not in the page, so that every client of that process reaches the same root, and the `tet` package needs nothing but Node.js: no native admin service. `tet root` listens at `127.0.0.1:8787`; `--address` and `--listen` change that. Anyone who reaches it at another address controls the root: it asks for no password. Which `Host` and `Origin` it answers is in [`tet root`](tet.md#tet-root-folder).

## Talking to the root

The page posts to `/api/root`: `status`, `upload`, `create`, `start`, `pause`, `link`, `place`, `places`, `package`, `param`, `conflict`, `make-root` and others. There is no way to send the root an arbitrary line. Commands about devices (`link`, `place`, `nickname` and the like) go one at a time, in the order the organizer gave them (`rootCommand` in `web/app.js`): a device dragged off the map and back on reaches the root as off, then on, so that its notes keep the last.

A device that is not the root answers only `status`, with `root` false and `loaded` false; everything else is refused (`Connected station is not a TET root`). `make-root`, bound like a command to what the page saw, sends it `root 1 now` and answers with its status as the root ([console](console.md#root-01-now)). The page sends it only for the device the organizer picked as the root, and asks first (`showRoots` in `web/app.js`).

`upload` stores a setup under its number (`store` in `src/root.cpp`). `create` takes the setup's number, four hexadecimal digits. `session` reads the loaded session: its number, the root, the game, the setup's number and the setup as the root holds it. The workspace keeps it with the game it was made from only if that setup is the same (`record-session` in `src/core.cpp`).

For [bundles](setups.md#bundles): `package` with `id` reads a game's package back from the root's library, as hex in `artifact`, and
refuses an object that is no package. `places` with `setup`, four hexadecimal digits, reads where the root's notes of that setup place
devices: `places`, each with `id`, `map`, `x` and `y`. `place` writes the notes of the loaded session's setup, or with `setup` those of
that setup, loaded or not, also with no session loaded (`say` in `src/root.cpp`). All three read and store the notes object with the
library's own commands (`has`, `read`, `put`).

For the [schedule](admin.md#schedule): `schedule` reads the game's schedule and the timeline with the root's `schedule` and `timeline` ([console](console.md#schedule)): `steps`, each with `step`, `action`, `clock`, `seconds`, `prepared`, `state` (`done`, `prepared` or `waiting`) and `at`, when it was done or takes effect; `entries`, the timeline's starts, pauses, cancels, marks and provisioning, each with `entry`, `kind`, `time`, `cancelled`, and `at` and `step` or `target`, and its lasting or prepared game events (`kind` `event`, with `type`, `at`, `step` and `ends`, its end in game ms) and their changed ends (`end`, with `target` and `length` in ms); `size`, the timeline's entries with the game's events; and `time`, the session's clock as the root's status said it after (`clock=`, `time=`), or null. Numbers decimal, times in session ms. A root from before the schedule refuses it with 409. `start` and `pause` with `in`, decimal seconds from 1 to 86400, schedule one that far from now (`start +<s>`) and answer its entry's number in `object`; `next` answers the step it did; `skip` takes `step`, `cancel` takes `entry`, decimal; `end` takes `entry`, and `extend`, decimal seconds from 1 to 86400, to make the lasting event last that much longer instead of ending it now, and answers its new length in ms. The proxy sends the root these lines, numbers in hexadecimal, and no other (`schedule` and `RootProxy::execute` in `src/root.cpp`).

A request that changes something says which root and session the page saw last, and whether the game ran: `mac`, `session` and `running` (`RootProxy::execute` in `src/root.cpp`). If the root's are others, nothing is done. The root's counter `seq` is not among them: devices that join move it, and a Pause would be refused while they do.

Before `install-package` sends a game, the service compares the root's format version (`format=` of `status`, empty from firmware that says none) with its own and with the game's, and refuses a game of another with 409 and what to reflash or rebuild (`format_refusal` in `src/root.cpp`); `inspect-package` refuses one of another version than the service's with 400. The page checks the same before it asks (`installPackage` in `web/app.js`). See [format version](storage.md#format-version).

Every answer carries the root's status, with `loaded` (it has a session), `started` (that session was ever started), and `root` (it is the root), as the root says them (`started=` of the console's `status`), and `capability` (`partial` or `full`), `computer` (the root runs in the service), `linked` (its radio is there) and `format` (its format version). The page does not make a game that needs a full root ready on a partial root (`createSession` in `web/app.js`), and says what would do. The page, Studio and the live view test those; none compares the session with zeros of its own, as the proxy formats "no session" its own way (`Status::no_session`).

Start and Pause for now are sent until the root's status shows them done (`retried` in `web/app.js`): after a refusal because the root changed meanwhile, or an answer that got lost, the page reads the root's status and sends the command again while the session is the same and `running` is not yet what the command asked for, up to 10 times. Every other command is never sent twice: if its answer got lost, the page reads the root's status, and the organizer decides.

## Where things are kept

- **In the workspace**: setups with their [map icons](admin.md#map-icons), maps with their pictures, [names](admin.md#names) of the values of 8 builds, the newest given (`save-names` in `src/core.cpp`).
- **In the root's notes of the setup** (`Notes`, written by `say` in `src/root.cpp` and by `link`): classes given by hand, places, nicknames.
- **In the browser**: nicknames for one session, unsaved edits, language, colours.

Every save in the workspace names the version it changes, so that two pages cannot undo each other unseen.

## Seeing the game

Every 5 seconds the page reads the root's copy of each device, and who met whom (`device` and `encounters` on the console). The list of devices, this view and the notes have no maximum of their own: the page reads as many devices as the root has, one line each. A read that takes longer than its time fails and asks for a refresh; the notes of a setup hold up to 65535 devices. A device is drawn at the last placed one it met, as told by the game's `onEnter` and `onLeave` and by cards: a game without them shows no one walking. Only a [full root](full-root.md) has these copies.

## In the app

[The app](app.md) holds the page in a frame, with `?app` on its address: the page hides its own switch and name, posts
`tet-page-mode` to the app each time it shows Prepare or the map, and its link to the flasher leaves the app. The app asks it through
`window.tetPage`: `run({artifact, setups})` installs a build, takes its setups, and starts a test session (Build and run);
`gameSetups(setups)` takes the setups of a build. In Studio's simulator the page is the same, run against `SimulatedGame`
(`studio/simulator`), which `window.tetSimulator` lets add its speed, its step and the god view's places and states
(`placements`, `fill`, `bar`), and which devices the game has stopped on by itself (`stopped`).

The page opens in Prepare unless the root's first answer shows a game that has begun (`loaded` and `started`): then on the map
(`opening` in `web/app.js`).

## Tests

`ctest --test-dir build-admin`. Some need a browser; see [its README](../admin/README.md).

```sh
python3 admin/test/try_page.py ready
```

prints the address of a page with a simulated root and a game ready to play, to try the page without devices. `running`, `fifty`, `device-error`, `unplug` and others are other situations.

## See

- [Console](console.md): what the root understands.
- [Sessions](sessions.md): sessions, the register, joining.
