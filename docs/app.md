# The app

Tet is one app with three modes, on the switch at the top right:

- **Editor**, the pen: Studio, where the game is written and built ([tutorial](tutorial.md)).
- **Prepare**, the wrench: the admin page's Prepare ([run a game](admin.md#prepare)).
- **Play**, the eye: the admin page's game, on the map ([run a game](admin.md#play)).

Prepare and Play are the admin page's own screens, `admin/web`, in a frame under the app's bar (`studio/src/app.ts`). Its bar keeps
its buttons; its own switch and name are hidden, as the app's switch takes their place (`?app` on the page's address, `inApp` in
`admin/web/app.js`). A host that cannot edit games has no Editor: the [admin page](admin.md) alone, at `/admin/`, is the app
without it.

A frame opens in its mode by its address. A mode chosen while its page still loads is kept, and the page told once it is ready and says its first
(`chosen` in `studio/src/app.ts`): Firefox gives up loading a frame whose address is touched before it has its document, and stays
white. A page that is not there after 15 seconds is said in its place.

The app is tested in Chromium, all of it, and in Firefox, where the tests open Play and Prepare on simulated and real devices and in an
agent session ([browser tests](development.md#browser-tests)). It is not tested in Safari.

It opens at `tet studio` ([the `tet` command](tet.md#tet-studio-folder)) and at `https://tet.vzorek.com/app/` ([the site](flasher.md#the-site)).

## The target

Prepare and Play show one of two kinds of root, as the button left of the hammer says: *simulated devices*, the flask, or *real
devices*, the plug. The caret beside it, or **Build → Simulated devices / Real devices**, changes it. The app remembers it
(`tet-app-target` in the browser).

- **Simulated devices**: the simulated root, in the browser (`studio/simulator`). The admin page runs against it as against a
  service: `/api/workspace` and `/api/root` are answered by `SimulatedGame` (`studio/simulator/game.js`) in a worker, and there is no
  device at a USB (`/api/host` answers 404). The simulated root is a full root, or a partial one as the game says. Its devices are
  the scenario's, with simulated players ([more about the simulator](tutorial.md#more-about-the-simulator)).
- **Real devices**: the admin page beside the app (`admin/?app`), with the root that it reaches: the root of `tet studio`
  (`/api/root`, `/api/host`), or, on the site, a board at the browser's USB over Web Serial. A host without the admin page beside it,
  such as Studio's development server, offers only simulated devices.

Both are the same page and show the same, with the same names of the game's values ([names](admin.md#names)): a device is a dot on the map, or the [map icon](admin.md#map-icons) that Prepare gave it,
and pressing it shows its game state in its box. Nothing draws what a device shows: a render [calls its board](screens.md#what-a-device-can-do),
and the simulated board only keeps the calls.

## Build and run

**▶** (F5) builds the game and runs it on the target, in Play:

- **Simulated devices**: a new simulation of the game. Its root installs it, makes it ready with the setup of the scenario's values
  and devices, named *Scenario*, places the devices that stay in one place on the map *Playing field*, and starts it. **Play it
  again from the start**, in the bar, is a new simulation of the same build. The game's own setups, of `setup.ts`, stand in Prepare beside the
  scenario's, each under its own number; the scenario's takes the first number that is free (`prepare` in `studio/simulator/game.js`).
  They are not what **▶** plays: their rows are for real boxes, so most simulated devices would have no class. Made ready by hand, a
  setup reaches the simulated devices whose `identifier` its rows name. The workspace has room for 16 setups, *Scenario* included: the
  page's notice names those of the game's own that did not fit, at every **▶** until they do.
- **Real devices**: the page installs the build on the root, keeps the names of its values ([names](admin.md#names)), takes the game's setups (below), makes the first one ready in a test
  session, `<setup> · test`, and starts it (`tetPage.run` in `admin/web/app.js`). Without a root, it opens Prepare and asks to
  connect one. A test session that runs is paused first.

Test sessions do not fill the workspace, which holds at most 16 setups and 32 sessions. **▶** takes the setup's test session again while
the setup is the same and it has fewer than 16 runs. Otherwise it makes a new one, and deletes the setup's test sessions before it, with
their runs, the one that was on the root once the new one is there (`dropTests` in `admin/web/app.js`; `delete-session` with `runs=1`
in `admin/src/core.cpp`). A test session is one named `<setup> · test` after the name its setup had when it was made: a session given
that name by hand is taken for one. A setup of the game that a build no longer has is deleted as the build's setups come in, if Prepare
did not change it and no session was made from it (`gameSetups`, `delete-setup`).

What shows only as a game is played on simulated devices is listed there too (`addProblem` in `studio/src/main.ts`). A player of
`players.ts` sent to a device that the scenario lacks is told at its place in `players.ts`, and the game does not start. A device whose
game stops by itself, as when its render throws, has a red dot, stands first in the list of devices, and its box says why; a notice in Play
says so too, and the Editor's list names the device adapter that it runs. The reason is the device's own (`Node::problem`), which has no
line. It is the god view that says it: the root only stops hearing from the device.

A session on the root is thrown away only after a question. One that the app started as a test session (`tet-test-sessions` in the
browser) asks only once it was played, and its question has **Don't ask again** (`tet-discard-tests`); any other asks each time,
without that box. Cancelled, nothing changes.

The root plays the newest revision of a game, and of two builds of one revision either. So with real devices, a build that the root
holds another build of its revision for, or a newer one, takes the revision one above the newest there: the app writes it to
`revision` in the project's `game.build.json`, builds again, and goes on, and its status line says so (`build` and `raiseRevision` in
`studio/src/main.ts`). The page tells it the revision from the root's catalog (`tetPage.neededRevision` in `admin/web/app.js`;
`revisionFor` in `admin/web/setups.js`). The same build again keeps its revision. The root's rule stays as it is: should the root still
play another build after all, the page says so, and asks to raise `revision`. An agent's build is never raised: it builds in a session of its
own, or, told to act in the person's page, gives the real root's page nothing ([agents in the app](tet.md#agents-in-the-app)).

While it builds, the hammer turns, and the bar beside it says *Building…*; then *Built* for some seconds, or *Build failed* in red,
which stays until a build succeeds or the game runs, with **Problems**, which opens the Editor at its list of problems. A scenario that
does not fit the game fails the same way. A build with warnings says how many, as its game plays all the same; **▶** lists them in the
Editor as the hammer does, errors first, and with them the mistakes of `scenario.json` and `players.ts`. So the bar says it in Prepare and Play too, where the Editor's status line is out of sight (`buildState` in
`studio/src/main.ts`).

**Build** (Ctrl+B), the hammer, builds only. With real devices, it raises the revision as **▶** does, and its setups reach the page as
they do on **▶**; with simulated devices, the newest build's setups reach it once real devices are picked (`built` in
`studio/src/app.ts`).

## Setups changed in Prepare

The game's setups, as the build makes them ([setups](setups.md)), come into the workspace under their numbers. What Prepare
changes in one of them is a *patch* over the game's: its row says *changed here*, and the arrow beside it, **Back to the game's
setup**, drops the patch after a question. The patch stays over builds whose setup is the same. A build that changes the setup
drops the patch, and the page of real devices says so. `follow` and `followAll` in `admin/web/setups.js` decide it, for the page and
the simulated root alike. On simulated devices the row of *Scenario* does not say *changed here*: that setup is not the game's.

Map icons are not part of the patch: they stay with the workspace's setup over builds, also when the patch is dropped
([map icons](admin.md#map-icons)).

The page keeps the game's setups as it last saw them (`tet-game-setups-<mode>` in the browser). The simulated root keeps its
workspace, what Prepare made of the setup, and the session it made with the project, for the next simulation (`tet-simulated-<project>`,
`keep` in `studio/simulator/game.js`, which the worker gives the page). The next simulation takes up the same setup, and deletes that
session, with its runs on a root that is gone, before it makes its own: the kept workspace does not fill up.

## Bundles

A [bundle](setups.md#bundles) is a game, and perhaps setups of it, in one file, to pass on to an organizer.

- **File → Export bundle** in the Editor downloads the built game, `<name>.tet-bundle`: **Game alone**, or **Game and its setups**,
  as the build makes them (`exportBundle` in `studio/src/main.ts`).
- **File → Open bundle…** in the Editor opens one on the target, in Prepare (`openBundle` in `studio/src/app.ts`). With real devices,
  on the root of the admin page beside the app, which asks first. With simulated devices, the app asks first whether to play the
  bundle's game in place of the project's; then it simulates that game (`bundleGame`): the root, and the devices of the setup that was
  made ready, else of the first, each of the class and with the values of its row, where the setup placed it, else around the root, all in
  reach of each other, without players. The setup's values for the game, numbers and lists of names, go with it. Its page then opens the bundle on them without a second question. What Prepare made of the project's own
  game stays as it was: **▶** plays that again.
- In **Prepare**, the file icon, which installs a game from a file, opens a bundle too; and a setup's **More → Export bundle** exports
  its game with all its setups as Prepare left them ([admin page](admin.md#prepare)).

Opening asks first, installs the game, takes the setups with their map pictures and places, and makes ready again each that was, the
first on the root (`openBundle` in `admin/web/app.js`, `tetPage.openBundle`).

## Words

The bar, the target's menu and the Editor's menus follow the language that the admin page shows, English or Czech, and change
with it (`studio/src/words.ts`; `bricks-language` in the browser). The Editor itself, its files and its build messages are in
English. In Czech the mode Prepare is *Příprava*; a setup is a *příprava* too.

## God view and root view

In the simulator the bar has one switch more, the eye or the plug (`tool-view` in `studio/simulator/simulator.js`):

- **God view**: everything the simulator knows. Dots stand where the devices really are, and a device's box shows its own state,
  also under a partial root.
- **Root view**: only what the root knows. Devices stand at the fixed devices they meet, as on a real root, and a box shows only
  the state that the root keeps.

Prepare is the same in both. The choice stays in the browser (`tet-simulator-view`).

## Where it opens

The app opens in Prepare, unless the root is running a game, or has paused one: then in Play. The admin page alone does the same
([run a game](admin.md#open-it)). `?open=editor`, `?open=prepare` or `?open=play` on the app's address opens that mode.

## For agents

The seams that a tool driving the app uses: `window.tetPage` in the admin page (`run`, `gameSetups`, `openBundle`), and `window.tetSimulator`
with the messages between the app and the simulator's page (`tet-simulator-ready`, `tet-simulated-game`, `tet-simulator-kept`,
`tet-simulator-again`, `tet-simulator-failed`, `tet-page-mode`). `tetSimulator.agent` is what such a tool may do in the simulation
(`studio/simulator/agent.js`); an agent session asks its own game through the same, in Node.

An agent's game runs in an agent session, a `tet studio --session` of the
project on a port of its own, and the page that opens it watches that game: it shows the session's simulation, in Play, and sends
what it does there to the session, whose game runs in Node (`watch` in `studio/simulator/simulator.js`, `watchSession` and
`runSession` in `studio/src/main.ts`). Its bar has another colour, and a robot with the session's name, so that it is not taken for the person's own page. There, **▶** and
**Play it again from the start** have the session play anew, and only
simulated devices can be picked, as the session serves no admin page. The person's own page takes an agent's requests only when the
agent is told to act on the person's session: then it builds and runs as the hammer and **▶** do, and passes the rest to
`tetSimulator.agent` (`agentAnswer` in `studio/src/main.ts`, `studio/src/agent.ts`). Such a run switches the page from real devices
to simulated ones only when the agent says it may (`switchTarget`), and an agent's build gives the real root's page nothing. The
sessions, and the tools, are in [agents in the app](tet.md#agents-in-the-app).
