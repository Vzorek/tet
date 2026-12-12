# Radio

Every message that devices send each other. They use ESP-NOW, on one channel, without encryption, and the mesh of bricks' `disnet` (`mesh.hpp`). A message is at most 1447 bytes, and all are sent to everyone in reach; all but those to neighbors are passed on by whoever hears them.

Numbers are little endian. The tables say what is in a message; the bytes are in `radio/frames.hpp`, `partial/frames.hpp`, `shared/gossip.hpp`, `session_control.hpp` and `linking.hpp`.

## Who sends when

A device sends at most four messages a second (`airtime.hpp`), where a long one counts as one for each 250 bytes, and those it passes on do not count. The root answers everyone, so it sends one more a second for every 8 devices it admitted, up to 16 at 96 devices (`Airtime::serve`). Sixteen is four devices' worth, and sixteen messages of 250 bytes take about 4 % of the air: at 100 devices the root's acknowledgements and answers each name many devices, so more messages would add air but little news. What matters most goes first:

1. the root's commands
2. the root's acknowledgements
3. the register
4. values of the game
5. events and requests for the root, and joins
6. transactions
7. neighborhood values, and what is carried for others
8. corrections
9. games

Games get at least one message in four.

A device passes on others' messages by the same order, then first come first served, at most 2000 bytes a second, and drops one it could not pass on within 2 s (`mesh.hpp` in bricks' `disnet`). When it holds too many, it drops the least important. It never drops its own: one that does not fit pushes out a less important message of others, or waits until there is room. It passes on the first copy of a message it hears, or a later one if no copy went on before. It remembers a message for 4 s.

Each pass of the firmware's loop, every 20 ms, reads every message heard since the last (`radio/firmware_mesh.hpp`).

## How far

A message goes to the neighbors, to everyone (*flooded*), or toward the root, which travels as a flooded one but never with a TTL below 2. Only those in reach hear a message to the neighbors, and nobody passes it on. The others travel so many hops as their number, the *TTL*, says: with 2 the neighbors' neighbors hear them too. While a game is on the TTL starts at 10. Otherwise it is 3. It grows by 2, up to 16, when messages do not arrive while the channel is quiet, and falls by 1 each minute, never below 2 nor above 63 (`radio/flood_ttl.hpp`). The channel is quiet while the frames a device's radio heard in the last 4 s, every copy counted, took less than 15 % of the air: in a busier one messages are lost to collisions, and a longer reach would only add to them. `ttl=` in `status` shows it.

## Games and sessions

| Message | Contains | Sent |
| --- | --- | --- |
| `'A'` offer | version, id, device type, whether it is a root, name | to neighbors, every 2 s |
| `'W'` want | what it wants, which pieces are missing | to the root, as a neighbor |
| `'K'` piece | of what, its size, the number, the bytes | by the root, to neighbors, when asked |
| `'R'` register | see [sessions](sessions.md#the-register) | flooded by the root at a command; to neighbors for 10 s after a new command, and to a neighbor that is behind |
| `'r'` summary | the register's counter, session and root, the sender's clock, the latest clock it knows of, how many devices from the root's clock it is | to neighbors, 0.1 to 2 s apart (Trickle), once the register is 10 s old; to ask a neighbor that is ahead |
| `0xc3` join | session, id, class, setup row, device type, name | to the root |
| `0xcb` link | session, what, then for a class, none or blink the device's id (and the class); for joined each device's id, class and owner number, up to 130 | joined: flooded by the root, gathered for half a second; the rest to neighbors |
| `0xcc` card | session, the card's id, class and label | to the root, by its host |

Only the root gives out games and setups, to devices that hear it straight (`replicator.hpp`). Devices pass none on.

## Play

| Message | Contains | Sent |
| --- | --- | --- |
| `0xc0` state | session, sender, its class, the game's values, the sender's neighborhood values | to neighbors, as often as the game says and when a value changes |
| `0xc1` events | session, id, number of the first, then each with its length | to the root |
| `0xc2` acknowledgement | session, then each device's id and its last event that the root has | flooded by the root |
| `0xc5` offer | session, sender, its class, kind of transaction, to whom, its number, when it ends, data | to neighbors |
| `0xc6` answer | session, sender, and for each offer: yes, no or finished | to neighbors |

## With a full root

| Message | Contains | Sent |
| --- | --- | --- |
| `0xbc` published | session, then each owner's global values with its class | to neighbors |
| `0xc7` correction | session, device, number, values | flooded by the root, while paused |
| `0xc8` writes | session, then each change of a value of the game or of a device's own values that `all` reads | flooded once, then to neighbors who lack it |
| `0xc9` answer | session, its number, the values of the game, and which changes of each device are in them, with the device's values that `all` reads | flooded by the root, then to neighbors |
| `0xca` digest | session, the last answer it has, the last change of each device | to neighbors |
| `0xb4`, `0xb9`, `0xba` | histories of games with `"liveCorrections"`; the last two carried for others | flooded |

## Getting to the root

A device numbers its events and sends those the root has not acknowledged: at once, after 1 second, after 2, 4, and then every 8 (`radio/uplink.hpp`). It never gives up. In a running game with shared values they give way to those: they wait up to a minute, and are sent again after 5 seconds, then up to every 5 minutes.

With a full root, a device that does not hear the root also keeps other devices' events for up to ten minutes, and passes them on when it hears the root again (`bayou/relay.hpp`). It keeps them by each device's id.

## Neighbors

A message heard straight from its sender has a strength, in dBm. A device's neighbors are those it heard lately; one is `touch` or `near` by how strong it is heard (`partial/neighborhood.hpp`). The numbers come from the game: see [distance](rules.md#distance).

## See

- [Architecture](architecture.md): what the messages are for.
- [Full root](full-root.md): values of the game.
- [Console](console.md): `peers` and `status` show what is heard.
