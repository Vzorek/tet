# Porting

How to make Tet run on another type of device. A type is a folder in `devices/` with a firmware project; everything else is shared, in `include/`.

Start from a copy of `devices/semaphore`, the simplest.

## The hardware

A class that is a `Hardware` (`include/bricks/tet/hardware.hpp`):

- **`Events`**: the list of its event types. Each has a `name`, by which a [device adapter](screens.md) turns it into an event of the game. One with [parameters](screens.md#parameters) gives them by `parameters()`: an array of `EventParameter`, each a name and a number, in the order the device type declares them.
- **`on<Event>(handler)`**: Tet asks to hear of an event.
- **`State`**: what it can show; `std::optional<std::string>` is enough. Empty when the game shows nothing.
- **`apply(state)`**: shows what the game's `render` gave.
- **`error(error)`**: the game has stopped by a hard error; shown instead.
- **`guest()`**: the kind of guest on its reader, or nothing.
- **`reading(name)`**: what a sensor shows, or nothing.
- **`physical_version()`**: a number that grows each time a reading may have changed.

`error` is called on every tick, `apply` at least once a second, so compare before you redraw.

## The node

`Node` (`node.hpp`) is Tet on one device. It needs the hardware and

- **the storage**: two flash partitions, one for the journal and a LittleFS one for games and setups; see [storage](storage.md#partitions);
- **the device's id**: its MAC address;
- **its type**: the name of the folder;
- **the radio**, for packets up to 1447 bytes: the mesh of bricks' `disnet` over ESP-NOW (`RadioLink` and `Mesh`). Give `node.send` its `send` and `node.writable` its `writable`; the mesh says how far each packet goes, and repeats them. `radio/filtered_radio.hpp` lets the console's `hear`, `isolate` and `loss` drop what a board hears;
- **`on_failure`**: writes a hard error to the log of failures;
- **whether it is the root**, and whether it can be a full one;
- **random numbers**.

Then, in one thread:

```
mesh.poll(now, [&](auto& m) { node.receive(m); });  // what the radio heard
node.poll(now);                                       // always
node.tick(now);                                       // for the screen
node.visit(card, input, now);                         // when a card is held to the reader
```

NOTE: a device that runs out of memory must call `node.stop(Error::Memory, ...)`, which the folders' `main.cpp` shows.

A full root needs several megabytes of memory and of journal.

## Making it known

1. `ts/analysis/device-types.ts`: the type's events with their parameters, and `hosts: ["nfc"]` if it reads cards, so that the build can check games. Then `npm run declare:devices` in `ts/` writes the events into `ts/games/authoring.d.ts`.
2. A screen for it in the games that are to run on it. Only the root can play a class without one.
3. [Devices](devices.md): a paragraph.

## See

- [Architecture](architecture.md): what happens inside.
- [Console](console.md): what its console should know.
