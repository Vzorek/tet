# Troubleshooting

## A device does not join

- It says `unassigned`: nobody told it what it plays. Give it a class on the [admin page](admin.md#prepare).
- It says `waiting for the root`: the root is off, or it is too far. Within reach of the root, or of a device that has joined, it joins by itself.
- It has another version of Tet, which speaks differently. [Install](devices.md#building) the same on all.
- Its firmware is for the test bench, with a weak radio.
- The game has no [screen](screens.md) for its type.

## The admin page does not connect

- Another page or program uses the root: close Studio and other admin pages.
- The cable only charges: try another.
- The device is not set as [root](devices.md#one-of-them-is-the-root).
- After an error about a lost answer, look at what the root has before you try again. The page never repeats a command by itself.

## A device shows an error

The game on that device has stopped. The others go on. A new session brings it back; a restart alone helps where the reason is gone.

- **`StorageFull`**: its memory for the game's record is full. Ask the designer for a game with fewer events. With "library full", its library has no room for the session's setup or game: `wipelib` on its console, then bring it near the root ([storage](storage.md#the-library)).
- **`Journal`**: that record is damaged.
- **`Clock`**: the session lasts too long.
- **`Requests`**: it asked the root too often, or changed values of the game, or its own values that `all` reads, too often: 4,294,967,295 of either in a session. On a root with a full root's game: its own events and the requests of all devices changed values of the game that often, or one device asked it that often ([limits](errors.md#limits)).
- **`Setup`**: its class or values do not fit: give it another class, or correct the setup.
- **`Package`**: the game does not load here. Install it again, or update the device.
- **`Memory`**: the game is too big for this device.
- **`Logic`**: a mistake in the JavaScript of the game's rules. It stops every device that comes to it.
- **`Internal`**: anything else, such as a mistake in a screen.

If it shows on the root, the others play on, but without what needs the root. Make a new session.

## A warning

The game goes on. The bell of the admin page shows:

- *A check objects*: something that must always be true is not. The designer knows what it means.
- *The timeline is full*: the root can send no more messages to all. The rest of the game works.
- *Lost track of a device*: until a new session, the root does not know its state. The device itself plays on.

On a device, `warning` in its [`status`](console.md#status), or `TET WARNING` on its console:

- *setup N differs from the root's*: the root holds another copy of the setup than the device plays. The device plays on with its own. Bring it beside the root: it fetches the root's copy and goes on with it.

## The game paused by itself

The root lost its power, or restarted, while the game ran. A game never goes on by itself after that: the root pauses it as of the last time it saved, up to 10 seconds before the power went ([the clock](sessions.md#the-clock)). Press **Start** on the [admin page](admin.md#play) when you want it to go on.

## Devices follow another game

There is another root in reach: a game run next door, or a board on the bench left on as a root. Devices follow any root they hear, so the two take them back and forth ([the register](sessions.md#the-register)). Switch the other root off, or make it an ordinary device ([the root](devices.md#one-of-them-is-the-root)). One root in an area at a time.

## A device does not start

- It goes on restarting, or its screen stays dark: [install Tet](devices.md#building) again, and [erase everything](console.md).

## Devices notice each other too late or from too far

Distance is judged by the radio, so bodies and walls matter. The designer can change [the distances](rules.md#distance).

## See

- [Errors and limits](errors.md): when a game does not build.
- [Console](console.md): for a closer look.
