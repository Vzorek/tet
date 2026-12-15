import { isDeepStrictEqual } from "node:util";
/** Assertions are separate from the simulation scenario; they never alter execution. */
export function checkExpectations(frame, actions, value) {
  if (!Array.isArray(value) || value.length > 256)
    throw Error("expectations.json must be an array of at most 256 assertions");
  const failures = [];
  for (const [index, e] of value.entries()) {
    if (!e || typeof e !== "object" || Array.isArray(e))
      throw Error("Invalid assertion " + index);
    let actual;
    if (Object.hasOwn(e, "device")) {
      if (
        !Number.isInteger(e.device) ||
        e.device < 0 ||
        e.device >= frame.devices.length ||
        !["shown", "told", "state", "status", "error", "problem"].includes(e.field)
      )
        throw Error("Invalid device assertion " + index);
      actual = frame.devices[e.device][e.field];
      if (
        Object.keys(e).some((k) => !["device", "field", "equals"].includes(k))
      )
        throw Error("Unknown assertion field");
    } else {
      if (Number.isInteger(e.action) && e.action >= actions.length)
        throw Error(`assertion ${index} is about action ${e.action}, but scenario.json has ${actions.length} actions, counted from 0. Mend the assertions, or delete expectations.json`);
      if (
        !Number.isInteger(e.action) ||
        e.action < 0 ||
        e.action >= actions.length ||
        typeof e.accepted !== "boolean" ||
        Object.keys(e).some((k) => !["action", "accepted"].includes(k))
      )
        throw Error("Invalid action assertion " + index);
      actual = actions[e.action].accepted;
    }
    const expected = Object.hasOwn(e, "device") ? e.equals : e.accepted;
    if (Object.hasOwn(e, "device") && !Object.hasOwn(e, "equals"))
      throw Error("Assertion requires equals");
    if (!isDeepStrictEqual(actual, expected))
      failures.push({
        file: "expectations.json",
        assertion: index,
        expected,
        actual,
      });
  }
  return failures;
}
/**
 * The devices' errors and problems that `expected` has no assertion about: those still fail the test. An assertion about a
 * device's `error` or `problem` takes it as expected, and checks it itself.
 */
export function expectedFaults(faults, expected) {
  const about = (device, field) =>
    expected.some((e) => e.device === device && e.field === field);
  return faults
    .map((f) => ({
      ...f,
      error: about(f.device, "error") ? null : f.error,
      problem: about(f.device, "problem") ? "" : f.problem,
    }))
    .filter((f) => f.error || f.problem);
}
