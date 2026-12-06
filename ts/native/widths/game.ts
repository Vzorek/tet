import { definePackage, DeviceClass, object, local, event, self, all, sequence } from "../authoring.js";

// One class with every width (tet/docs/state-layout.md#widths) and device id guards, built by both backends so that
// bayou_widths_tests checks that the native reference backend and the runtime agree byte for byte.
export const player = new DeviceClass("player", {
  state: object({
    small: local.number({ min: 0, max: 200 }, 5), // u8
    medium: local.number({ min: 0, max: 60000 }, 300), // u16
    large: local.number({ min: 0, max: 100000 }, 70000), // u32
    owner: local.device(),
    host: local.device(),
  }),
});

// Under remoteReconciliation: "always" every event declares a merge action; each here is its action again.
const values = event.capture({ small: event.u32(0, 255), medium: event.u32(0, 65535), large: event.u32(0, 200000) });
const store = sequence(player.state.small.set(values.small), player.state.medium.set(values.medium),
  player.state.large.set(values.large));
player.registerEvent("store", values, player.state.small.atLeast(0), store, store);

const grow = sequence(player.state.small.addClamped(100), player.state.medium.add(1000),
  player.state.large.subtractClamped(80000));
player.registerEvent("grow", all(player.state.small.atLeast(1), player.state.medium.atLeast(1)), grow, grow);

const card = event.capture({ host: event.device() });
const claim = player.state.owner.set(self.id);
player.registerEvent("claim", player.state.owner.absent(), claim, claim);
const visit = player.state.host.set(card.host);
player.registerEvent("visit", card, all(player.state.owner.is(self.id), player.state.host.isNot(card.host)), visit,
  visit);
const release = sequence(player.state.owner.clear(), player.state.large.add(1));
player.registerEvent("release", all(player.state.owner.present(), player.state.host.present()), release, release);

export default definePackage({
  root: "full",
  // Built by the native reference backend too, which replays whole events, local writes included.
  remoteReconciliation: "always",
  classes: [player],
});
