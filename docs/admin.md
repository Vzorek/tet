# Run a game

The *admin page* is where the organizer prepares a game, starts it and watches it. It needs the [root](devices.md#one-of-them-is-the-root), connected by USB.

Under **Prepare**, the organizer says how the device at the USB is used: as the root, or as the gateway of this computer, which is then the root, and which may also play ([the root](#the-root)). Connecting a device asks nothing.

## Open it

- **In the app**: Prepare and Play of [the app](app.md) are this page, at `tet studio` and at `https://tet.vzorek.com/app/`, beside the game's Editor.
- **In a browser**: the page that needs no service, at `https://tet.vzorek.com/admin/`, in Chrome, Edge or a new Firefox. Once opened, it works without internet. Press the plug and choose the device. Its chip in the bar leads to the [flasher](flasher.md), which puts firmware on devices; it asks first while a root is connected.
- **With Studio**: `tet studio` on the game's folder serves the page too, at the address it prints after `Admin:` ([the `tet` command](tet.md#tet-studio-folder)). The folder is its workspace. On a computer without a screen, such as a Raspberry Pi, `tet root` serves the page and the root alone.
- **On a laptop**: the admin service, at `http://127.0.0.1:8787/`. It connects by itself. It can also be the root itself, for a game with a full root, with any device at its USB as the root's radio ([on a computer](full-root.md#on-a-computer)).
- **On a phone**: the Tet Organizer app for Android. Press **USB root**; or **Full root**, for the app to be the root itself with a `semaphore` at its USB as the root's radio.

[How it works](admin-internals.md) says how to build each. What you prepare stays where you prepared it. To move it, use **Save everything to a file** under **More**, in the browser.

The page opens in **Prepare**, unless the root is running a game or has paused one: then in **Play**, on the map. An address that ends in `#prepare` or `#map` opens there.

The bar on top has the buttons for playing, the panel on the right those for preparing. Pointing at one says what it does.

## Prepare

Press **Prepare**, the wrench.

1. **Install the game**: the file icon, then the file that Studio exported, then the arrow beside its name. A [bundle](setups.md#bundles) opens instead: after a question the game is installed, its setups come in with their map pictures and the places of their devices, and those that were ready are made ready, the first on the root, which also does steps 2 and 5. Once for each root, while no game runs. Its details show the [format version](storage.md#format-version) it was built for; a root of another refuses it, and the page says whether to reflash the root or rebuild the game.
2. **Make it ready**: press the game. It loads on the root, paused.
3. **Switch the devices on**, near the root. They join by themselves.
4. **Give each a class**: in the list on the left, such as player or charger. Tick several to give all of them one. The lamp makes a device blink, and each shows what is on it: its name, and its [colour and marking](devices.md#colour-and-marking). The list offers every class of the game, each to the devices whose type can play it. A class the setup links by hand (`linkManually` in its [file](setups.md#a-setup-file), a `manual` row in its devices) gives its values to the devices linked to it, and the list warns above it while the class has fewer or more devices than the setup expects; so does the question before the start. A warning stops nothing.
5. **Place them**: drag what stays in one place from the list onto the map. The picture icon adds a picture of the place.
6. **Give them map icons**, if you like: tick devices and press the pin ([map icons](#map-icons)).

Before step 1, pick the root if it is not picked yet ([the root](#the-root)).

Only devices that nobody told what they are need step 4. A class can change at any time, also during the game: the page asks first, and the device starts its new class over.

A device gets the setup, the game and its class only from the root, close by. To set up or fix a device, bring it near the root.

### The root

**The root**, on top of the panel, shows the device at the USB: its MAC, what it is now (the root, a gateway or an ordinary device), whether it can be a full root alone, and its port. One device at a time: unplug it and plug in another, and the panel shows that one. With several plugged in, it shows the one the root uses, else the first that answers. Under it, a switch:

- **Use as root**: the device is the root. One that was not asks first: it stops playing as an ordinary device, and a game it ran as the root before is gone ([what it keeps](devices.md#what-it-keeps)). A gateway becomes an ordinary device first, and restarts.
- **Use as gateway**: this computer is the root, a [full root](full-root.md#on-a-computer), and the device is its *gateway*, the board that carries its radio. Any device can be one. One that is no gateway yet asks first: it stops playing as an ordinary device.
- **Use as gateway and play**: as **Use as gateway**, and the device goes on playing as an ordinary device, under its own MAC, beside the root ([a gateway that plays](full-root.md#a-gateway-that-plays)). One that is not such a gateway yet asks first: it restarts. The panel says *Gateway that plays*.

A device that is the root or a gateway already is used as such when it is plugged in, without a question. The root can be changed only until a game is made ready.

With this computer as the root, its gateway may answer as an ordinary device again, after `gateway 0` on its console or flashing it anew. The panel then shows it as an ordinary device and marks no use. The root does not take it back by itself: pick its use again, *Use as gateway* or *Use as gateway and play*, and agree, and it is the radio again. This works also with a game made ready, because the root stays the same (`astray` in `showRoots`, and `make-root`, which a root on a computer whose radio is not there passes on as `root 1 now`).

That holds when the root is unplugged too. Once its game is made ready, `tet studio` and `tet root` wait for the same board, known by its USB serial number or its MAC, at whatever port it comes back: the panel shows it as unplugged, and takes no other device, not even one that is a root already. The page asks for it in Play too, so the board is the root again soon after it is plugged in. Once the root says it has no game made ready, it can be changed again. To give up on a board that does not come back, press the cross beside it, **Stop waiting**, and agree: the host forgets it, and the next root or gateway plugged in is used as usual. The game made ready stays on that board, and a new root starts without it. With this computer as the root, the game stays on this computer, and a new gateway takes it up.

**Use as gateway** needs `tet studio` or `tet root`, or the admin service started with `--full-root`; **Use as gateway and play** needs `tet studio` or `tet root`. The page without a service and the admin service show the device at the plug, and offer only the use they serve.

### Setups

A *setup* holds what a game needs to know beforehand: its values, and which devices and cards get their own. Without values, you need none: press the game itself.

**Load a setup file**, under **More**: a file from `.tet/setups/` that `tet build` made of the game's [setup files](setups.md), or one that Studio's **File → Export package** downloaded. A bundle brings its setups by itself. It opens in the form below; change what you like, and save. One with the number of a setup that is there already takes its place.

**New setup**, the plus, asks for a name, a number, the game, and:

- **Number**: from 1 to 65535. Devices know the setup by it. Left empty, it is the lowest one free.

- **Game values**: `duty=1 rounds=3`
- **Devices with their own values**, one a line: the device, its class if it is to play another than its own, its values:

  ```
  020000000001 player team=1
  name=B charger
  ```

- **Cards with their own values**, one a line; the class is needed:

  ```
  uid=0a0b0c0d0e0f truck load=3
  colour=2 truck
  ```

`uid` is the card's number without the `04` at its start. The row with its number counts; else the first that fits. You can also add a card with the plus over the list of devices.

A setup of the game that [the app](app.md#setups-changed-in-prepare) built, changed here, says *changed here*; the arrow beside it goes back to the game's setup.

**Export bundle**, under a setup's **More**, downloads its game and all its setups as one file, a [bundle](setups.md#bundles), each with what was changed here, whether it was made ready, its map icons, its map pictures and the places of its devices, to open on another computer. It needs the root that plays the game connected: the game and the places are read from it.

NOTE: the workspace holds at most 16 setups and 32 sessions. A session that was never played can be deleted under its **More**; the
test sessions of [the app](app.md#build-and-run) are deleted by the app.

NOTE: the root checks a setup only as it is made ready, and then says what is wrong.

NOTE: when a changed setup is put on the root under the same number, a device that has the old copy plays on with it until it is beside the root, and then fetches the new one ([sessions](sessions.md#the-register)).

## Map icons

On the map a device is a dot, or a square where it stays in one place. To tell them apart at a glance, give devices a *map icon*: tick them in the list, press the pin over it, pick an icon and a colour, and press the tick. The crossed-out picture takes their icons away, the cross leaves them as they were, and **Undo** in the note that follows puts back what they had.

- **Icons**: sixteen plain shapes, of one colour each: flag, star, house, tree, cross, circle, triangle, square, diamond, heart, skull, shield, key, eye, bolt and crown. Pointing at one names it.
- **Colours**: red, blue, green, yellow, orange, purple, black and white, for teams; or any other, with the last field.

In Prepare and in Play, the device is then drawn as its icon in its colour, in place of the dot or the square, and its row in the list shows it too. An icon only marks a device on the map: it does not show what the device looks like.

Map icons are kept in the workspace with the setup, and with every session made from it (`icons` of a setup, `save-icons` in `admin/src/core.cpp`; `pickIcon` and `mapIcons` in `admin/web/live.js`). A new session of the same setup starts with them; one of another setup starts without. Changing the setup's values in Prepare, or going back to the game's setup, keeps them. They are not a device's own, from one game to the next: the same device can have another icon in another setup.

They belong to this page alone. The game and the setup do not have them, the root never gets them, and nothing about them goes over the radio. Every host keeps them the same way, with the rest of its workspace: the admin service, `tet studio` and `tet root`, the page without a service, and the simulated root of [the app](app.md).

## Play

**Play**, the eye, goes back from preparing.

- **Start**: starts the game. Press it again to pause. Pausing reaches the devices one after another, as they hear of it.
- **New session**: the same game from the beginning, once paused. What was played is lost, and it cannot be loaded again. Then press **Start**.

Both ask first. Every [card](cards.md) begins anew too.

A device that is switched on later joins by itself, if it has a class. One that is switched off and on again goes on where it was.

When the root loses its power or restarts while the game runs, the game pauses, as of the last time the root saved, up to 10 seconds before. It stays paused: press **Start** to go on ([troubleshooting](troubleshooting.md#the-game-paused-by-itself)).

Keep one root switched on where the game is played. Devices follow any root they hear, so another game's root in reach, or a board left on as a root, takes them ([troubleshooting](troubleshooting.md#devices-follow-another-game)).

## Schedule

In Play, the panel on the right, which the last button of the bar opens, has the **Schedule**: what the root does by itself, as the game's [schedule](sessions.md#the-games-schedule) says, and the starts and pauses [scheduled](sessions.md#scheduled-starts-and-pauses) by hand. A root from before there were schedules shows none.

- **The steps**, in order: what each does, by its icon (start, pause, provisioning, its end, or an event of the game); when, by its clock: game time, after the step before, or after the first start; and its state, by an icon: done, prepared, waiting or skipped. A prepared step says how long until it comes, and at what time of day by this computer's clock; the one that comes next is marked. A done one says when.
- **Scheduled by hand**: under the steps, each start or pause scheduled from this page or the console that has not taken effect, with the time left.
- **Next step now**, the arrow to a bar: does the next prepared step at once, after a question, such as a pause the game would make in ten minutes. The steps after it count from then.
- **Later**, the stopwatch: a start or a pause in some minutes from now, by the session's clock. Set the minutes, 1 to 1440, with the field or its minus and plus, and press the start or the pause; it asks first. Every device applies it at that time by its own clock, also one out of reach then.
- **Skip**, beside a step not done yet: the step counts as done, without being done. It asks first.
- **Call off**, the cross beside what was scheduled by hand: it no longer takes effect. It asks first. To call off a prepared step, skip it.
- **Lasting events**: under them, each [lasting event](sessions.md#lasting-events) of the game underway, by its number in the timeline, with the game time left until it ends. The cross ends it now, the plus makes it last a minute of play longer (`end <n>`, `end <n> +60`, `endEvent`, `extendEvent` and `underway` in `admin/web/app.js`); each asks first. Every device ends it at the new time by its own clock. Any other length is the console's `end <n> <s>`, which takes the number in hexadecimal: the page's 10 is `a` there.

None of them works in provisioning, or once the game has stopped.

A step shows as skipped where the root marked it done without doing what it does: skipped, its prepared entry called off, or one on demand that found the game so already. One that sends an event of the game shows as done even when skipped, as the root lists only the game's events that last or are prepared.

**The countdown** in the bar, beside the game's state, is the game time left until a scheduled pause stops the game, as the devices count it down for their screens (`game.left`, [screens](screens.md#renderevent-api-ctx-dt)). It shows while one is scheduled; it stands still while the game is paused. A step's time left counts by the session's clock instead, which runs on in a pause, so the two differ by the time the game stays paused before then: paused, with a start scheduled in a minute and a pause an hour after the first start, the step says one minute more than the bar.

The page reads the schedule every 15 seconds, every 5 while the panel is open, and at once after each change, and again over the
next seconds, as the root moves the steps after one as it passes through its schedule (`readSchedule`, `showSchedule`, `stepState` and `gameLeft` in `admin/web/app.js`), with the `schedule` request of the service ([how it works](admin-internals.md#talking-to-the-root)), and counts down between reads by this computer's clock.

## Provisioning

**Provisioning**, the card with a pencil, is for preparing devices and cards while the game is paused: before it starts, or between its parts. No rules run, and devices show their provisioning screen. Press it again to go back to the pause. Both ask first. **Start** waits until then.

To set values, open the box of a device, or of a card held to a reader: each value has a field. Fill in those to change and press the tick. A partial root names values only with the game's [names](#names).

## Watch

The list on the left shows who plays. One not heard for a minute shows how long it has been.

The map shows where devices are. A square stays in its place. A circle walks; it is drawn at the last square it met, and fades as time passes. A device with a [map icon](#map-icons) is drawn as its icon instead.

Press a dot to see its state. Without the game's [names](#names), its values are only numbered. The pencil gives it a nickname for this session.

NOTE: the state of devices, and where they walk, show only in a game with a full root. Under a partial root the list says so, calmly,
and counts the devices that its root says joined.

A game with a full root needs a root that can be one: an S3 root, or this computer, with a gateway at its USB. Pressing such a game on another root says so. When the root runs in the service, a bell says when its board is unplugged: the game goes on, but the root hears nobody until the board is back.

## Names

The page shows the fields, events and classes of a game by the names its author gave them. The package and the devices hold no names:
they are for this page alone. So they come beside the game:

- **▶** in [the app](app.md#build-and-run) gives them to the page with the game.
- A [bundle](setups.md#bundles) has them in it.
- For a game installed from its bare `.tet`, add the file of names under **More** in **Game**: `.tet/names.txt`, which `tet build` writes, or
  `<name>-names.txt`, which Studio's **File → Export package** downloads.

Without names the game plays the same, and the page numbers its values, *field 0*, and its events. Each build has names of its own:
those of another build do not fit it, so a changed game needs its new file. The page keeps the names of 8 builds and drops the oldest for a
new one, but not those of the game on the root.

A table of names is at most 16 KiB. One larger, or that is no table of names, is refused, whichever way it comes
(`names_game` in `admin/src/core.cpp`, `namesGame` in `admin/web/setups.js`). If **▶** or a bundle brings names that cannot be kept, the page says
so, and the game is made ready all the same (`withoutNames` in `admin/web/app.js`).

## Change

In the panel on the right, which the last button of the bar opens:

- **Game values**: numbers the game lets you change while it runs. Type a new one and press Enter.
- **To decide**: a bell shows in the bar when a device did something that turned out to be wrong, such as hitting a monster that was dead already.
  - **Fix**: what the game suggests instead, if anything. The row says what it changes.
  - **Keep**: leave it as it is.

All can be undone for half a minute.

## When something goes wrong

The bell also shows what the root warns of. A red **!** in the bar says that the root has stopped, or lost track of a device. Other errors show only on the device. See [troubleshooting](troubleshooting.md).

## See

- [State](state.md#conflicts): where conflicts come from, for who makes games.
- [Cards](cards.md): which card becomes what.
