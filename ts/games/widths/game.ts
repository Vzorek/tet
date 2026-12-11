import { definePackage, deviceClass, event, self, all, device, number } from "../authoring.js";

// One class with every width (docs/storage.md) and device id guards; bayou_js_tests' widths::run runs it and
// checks its state bytes.
export const player = deviceClass({
  name: "player",
  state: { local: {
    small: number({ min: 0, max: 200 }, 5), // u8
    medium: number({ min: 0, max: 60000 }, 300), // u16
    large: number({ min: 0, max: 100000 }, 70000), // u32
    owner: device(),
    host: device(),
  } },
});

// Under corrections: "liveCorrections" every event declares a merge action; each here is its action again.
const values = player.input("store", { small: event.u32(0, 255), medium: event.u32(0, 65535), large: event.u32(0, 200000) });
const store = [player.state.local.small.set(values.small), player.state.local.medium.set(values.medium),
  player.state.local.large.set(values.large)];
player.on(values, store).precondition(player.state.local.small.atLeast(0), store);

const grow = [player.state.local.small.addClamped(100), player.state.local.medium.add(1000),
  player.state.local.large.subtractClamped(80000)];
player.on("grow", grow).precondition(all(player.state.local.small.atLeast(1), player.state.local.medium.atLeast(1)), grow);

const card = player.input("visit", { host: event.device() });
const claim = player.state.local.owner.set(self.id);
player.on("claim", claim).precondition(player.state.local.owner.absent(), claim);
const visit = player.state.local.host.set(card.host);
player.on(card, visit).precondition(all(player.state.local.owner.is(self.id), player.state.local.host.isNot(card.host)), visit);
const release = [player.state.local.owner.clear(), player.state.local.large.add(1)];
player.on("release", release).precondition(all(player.state.local.owner.present(), player.state.local.host.present()), release);

export default definePackage({
  root: "full",
  // bayou_js_tests runs its payloads through a Bayou journal (docs/full-root.md).
  corrections: "liveCorrections",
  classes: [player],
});
