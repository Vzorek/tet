# Tet documentation

Tet is a framework for running partially distributed outdoor games on constrained devices with some networking.

A *designer* writes a game, an *organizer* runs it, and *players* carry the devices. [CONTEXT.md](../CONTEXT.md) explains the words used here.

## Making a game

The quickest way is to ask an AI agent. Give it this:

```
Set up the tooling of https://github.com/Vzorek/tet for making games on this computer.
```

Then tell it what game you want: who plays, where, for how long, and how one wins.

- [tet.md](tet.md): the `tet` command, which you or the agent install: make, build and test games
- [tutorial.md](tutorial.md): make your first game by hand in Studio
- [app.md](app.md): the app, with its Editor, Prepare and Play, on simulated or real devices
- [rules.md](rules.md): say what happens and when: buttons, timers, conditions, devices near each other
- [state.md](state.md): what devices remember and share, and who decides when they disagree
- [cards.md](cards.md): use NFC cards
- [setups.md](setups.md): which devices and cards play what, with which values, written beside the game; bundles, a game and its setups in one file
- [screens.md](screens.md): show things on a screen, read buttons and sensors, add your own JavaScript
- [errors.md](errors.md): what the build's messages mean and what to do; the limits of a game

## Running a game

- [devices.md](devices.md): the device types, what each can do, how to put Tet on them
- [flasher.md](flasher.md): the page that puts firmware on devices, and how the firmware gets there
- [admin.md](admin.md): prepare, start and watch a game from the admin page
- [troubleshooting.md](troubleshooting.md): what to do when a device or a game stops

## Advanced

Tools:

- [console.md](console.md): debug a device with typed commands

Devices:

- [porting.md](porting.md): add a device type

How Tet works, for who changes it:

- [development.md](development.md): build and test Tet
- [architecture.md](architecture.md): the parts, the way of one event from a button to the root, and what a game that does not use a feature does not pay for
- [sessions.md](sessions.md): starting, pausing, joining, the clock; the timeline, the game's schedule, lasting events and late entries
- [radio.md](radio.md): every radio message
- [timelines.md](timelines.md): how messages get from device to device, in pictures
- [storage.md](storage.md): what devices keep, and the formats of games and setups
- [full-root.md](full-root.md): how a full root orders and corrects
- [compiler.md](compiler.md): how a game is checked and built
- [admin-internals.md](admin-internals.md): how the admin page works
