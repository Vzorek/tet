import { defineAdapter, definePoll } from "../authoring.js";
import type { charger } from "./game.js";

// Device type "generic": the hardware's "button" reading is a charger-mode pack's button, held to send `admin`; the
// charger node never presses it.
defineAdapter<typeof charger>(game => ({
  input() {
    return undefined;
  },
  render() {
    return `admin=${game.state.admin.get()}`;
  },
}));

definePoll<typeof charger>((_now, hardware) => ({ button: hardware.read("button") > 0 }));
