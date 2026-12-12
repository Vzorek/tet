# Timelines

How messages get from device to device. Time runs down; each arrow is one radio frame, and a red one is lost. What is in each message is in [Radio](radio.md).

Disnet, which sends the frames, neither confirms nor splits messages: Tet does. Only games, setups and sessions go in pieces; everything else fits one frame.

## To neighbors, once

Everybody in reach hears the same frame, and nobody confirms it. A neighbor that misses it waits for the next.

![A device sends that it has 5 goods. Neighbor 1 hears it, neighbor 2 misses it. 5 seconds later the device sends that it has 4, and both hear it.](diagrams/once.svg)

## Flooded

The TTL says how many hops a message may still go. Each device that passes it on sends it with one less, and one that gets it with 1 keeps it. A device passes on the first copy it hears; it passes on a later copy only if the first has not gone on yet, and otherwise ignores it. A message toward the root travels the same way, never with a TTL below 2.

![A sends with TTL 2. B passes it on with TTL 1. C keeps it. D hears nothing.](diagrams/flood.svg)

## Reliably

Events are numbered. A device sends them toward the root again after 1 s, 2, 4 and then every 8, until the root says that it has them.

![Events 5 and 6 go to the root through a device between. First they are lost. After 1 second they go again and arrive, but the root's ack is lost. 2 seconds later they go once more; the root has them already, skips them and sends the ack again, which arrives.](diagrams/reliable.svg)

With shared values it waits [longer](radio.md#getting-to-the-root).

## In pieces

A device asks for a whole game, and then for what did not arrive. The pieces come in any order.

![A device wants a game of 5 pieces from a neighbor. Pieces 2 and 4 are lost. It asks for 2 and 4, gets them, checks the hash of the whole game and stores it.](diagrams/pieces.svg)

## Brought up to date

What the root commands is in the *register*, which has a number. Neighbors tell each other the number of the one they have, in a short summary, and send the whole register to one that is behind, so a device that missed a command gets it from any of them.

![Device B is switched off. The root sends register 8, a start, to device A. Later B is switched on and sends the summary of its register, 7. A sees that its 8 is newer and sends the whole register to B, which then plays.](diagrams/catch-up.svg)

## Starting a game

NOTE: not built yet; today it works as in [Sessions](sessions.md#joining).

Beside the root, each device gets all that it needs to play. The start then goes from device to device, so one switched on late gets it from a neighbor. Dashed is what the organizer does.

![Beside the root, the organizer switches on device A, which gets the setup, the game and its class; then device B the same. The organizer takes both to their places, B switched off. The organizer starts the game: the root sends A the timeline, and A plays. When B is switched on, A sends it the timeline, and B plays.](diagrams/starting.svg)

## See

- [Radio](radio.md): what is in each message.
- [Sessions](sessions.md): starting, pausing, joining.
- [Development](development.md#diagrams): how to draw these diagrams again.
