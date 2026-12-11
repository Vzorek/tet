# Radio

Every message that devices send each other. They use ESP-NOW, on one channel, without encryption, and the mesh of bricks' `disnet` (`mesh.hpp`). A message is at most 1447 bytes, and all are sent to everyone in reach; all but those to neighbors are passed on by whoever hears them.

Numbers are little endian. The tables say what is in a message; the bytes are in `radio/frames.hpp`, `partial/frames.hpp`, `shared/gossip.hpp`, `run_control.hpp` and `linking.hpp`.

## Who sends when

A device sends at most four messages a second (`airtime.hpp`), where a long one counts as one for each 250 bytes, and those it passes on do not count. What matters most goes first:

1. the root's commands
2. the root's acknowledgements
3. the register
4. shared values
5. events and requests for the root, and joins
6. transactions
7. neighborhood values, and what is carried for others
8. corrections
9. games

Games get at least one message in four.

A device passes on others' messages in the same order. When it holds too many, it drops the least important. It never drops its own: they wait until there is room.

## How far

A message goes to the neighbors, to everyone (*flooded*), or toward the root, which travels as a flooded one but never with a TTL below 2. Only those in reach hear a message to the neighbors, and nobody passes it on. The others travel so many hops as their number, the *TTL*, says: with 2 the neighbors' neighbors hear them too. While a game is on the TTL starts at 10. Otherwise it is 3. It grows by 2, up to 16, when messages do not arrive, and falls by 1 each minute when they do, never below 2 (`radio/flood_ttl.hpp`). `ttl=` in `status` shows it.

## Games and runs

| Message | Contains | Sent |
| --- | --- | --- |
| `'A'` offer | version, id, device type, whether it is a root, name, the objects it has | to neighbors, every 2 s |
| `'W'` want | what it wants, which pieces are missing | to neighbors |
| `'K'` piece | of what, its size, the number, the bytes | to neighbors, when asked |
| `'R'` register | see [runs](runs.md#the-register) | flooded by the root, then to neighbors |
| `'M'` members | run, then each one's id, class and setup row | the same |
| `0xc3` join | run, id, class, setup row, device type, name | to the root |
| `0xcb` link | run, id, what to do: a class, none, or blink | flooded by the root |
| `0xcc` card | run, the card's id, class and label | to the root, by its host |

## Play

| Message | Contains | Sent |
| --- | --- | --- |
| `0xc0` state | run, sender, the environment's values, the sender's neighborhood values | to neighbors, as often as the game says and when a value changes |
| `0xc1` events | run, id, number of the first, then each with its length | to the root |
| `0xc2` acknowledgement | run, then each device's id and its last event that the root has | flooded by the root |
| `0xc5` offer | run, sender, kind of transaction, to whom, its number, when it ends, data | to neighbors |
| `0xc6` answer | run, sender, and for each offer: yes, no or finished | to neighbors |

## With a full root

| Message | Contains | Sent |
| --- | --- | --- |
| `0xbc` published | run, then each owner's global values | to neighbors |
| `0xc7` correction | run, device, number, values | flooded by the root, while paused |
| `0xc8` writes | run, then each change of a shared value | flooded once, then to neighbors who lack it |
| `0xc9` answer | run, its number, the shared values, and which changes of each device are in them | flooded by the root, then to neighbors |
| `0xca` digest | run, the last answer it has, the last change of each device | to neighbors |
| `0xb4`, `0xb9`, `0xba` | histories of games with `"always"`; the last two carried for others | flooded |

## Getting to the root

A device numbers its events and sends those the root has not acknowledged: at once, after 1 second, after 2, 4, and then every 8 (`radio/uplink.hpp`). It never gives up. In a running game with shared values they give way to those: they wait up to a minute, and are sent again after 5 seconds, then up to every 5 minutes.

With a full root, a device that does not hear the root also keeps other devices' events for up to ten minutes, and passes them on when it hears the root again (`bayou/relay.hpp`).

## Neighbors

A message heard straight from its sender has a strength, in dBm. A device's neighbors are those it heard lately; one is `touch` or `near` by how strong it is heard (`partial/neighborhood.hpp`). The numbers come from the game: see [distance](rules.md#distance).

## See

- [Architecture](architecture.md): what the messages are for.
- [Full root](full-root.md): shared values.
- [Console](console.md): `peers` and `status` show what is heard.
