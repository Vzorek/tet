import {
  definePackage, DeviceClass, environment, event, global, local, neighborhood, object, random, sequence, setup,
} from "../../authoring.js";

const root = new DeviceClass("root", {
  info: object({
    chapter: global.number({ min: 0, max: 15 }, setup.fromBundle("chapter")),
  }),
  state: object({
    chapterDays: global.number({ min: 0, max: 1000 }, 0),
    hazard: global.number({ min: 0, max: 100 }, 0),
    safeRoutes: global.number({ min: 0, max: 100 }, 4),
    publicTrust: global.number({ min: 0, max: 100 }, 30),
    supplyFund: global.number({ min: 0, max: 1000 }, 100),
    rescueSlots: neighborhood.number({ min: 0, max: 100 }, 12),
    relayPower: global.number({ min: 0, max: 100 }, 80),
    dispatchCredits: local.number({ min: 0, max: 1000 }, 60),
    medicalReserve: global.number({ min: 0, max: 1000 }, 100),
    recoveryTeams: neighborhood.number({ min: 0, max: 100 }, 8),
    questsRecorded: environment.GCounter(),
    suppliesDelivered: environment.GCounter(),
    sanctuaryOpened: environment.Flag(),
  }),
}, { singleton: true });

const advanceChapterDay = sequence(
  root.state.chapterDays.add(1),
  root.state.supplyFund.add(6),
);
root.registerEvent("advanceChapterDay", root.state.chapterDays.atLeast(0), advanceChapterDay, advanceChapterDay);

const triggerBlackout = sequence(
  root.state.relayPower.subtractClamped(35),
  root.state.hazard.add(15),
);
root.registerEvent("triggerBlackout", root.state.relayPower.atLeast(0), triggerBlackout, triggerBlackout);

const authorizeSafeRoute = sequence(
  root.state.dispatchCredits.subtract(5),
  root.state.safeRoutes.add(1),
);
const reconcileAuthorizeSafeRoute = sequence(
  root.state.dispatchCredits.subtractClamped(5),
  root.state.safeRoutes.add(1),
);
root.registerEvent("authorizeSafeRoute", root.state.dispatchCredits.atLeast(5), authorizeSafeRoute, reconcileAuthorizeSafeRoute);

const routeClosure = sequence(
  root.state.safeRoutes.subtractClamped(1),
  root.state.hazard.add(8),
);
root.registerEvent("routeClosure", root.state.safeRoutes.atLeast(0), routeClosure, routeClosure);

const fundRecovery = sequence(
  root.state.supplyFund.subtract(12),
  root.state.recoveryTeams.add(2),
);
const reconcileFundRecovery = sequence(
  root.state.supplyFund.subtractClamped(12),
  root.state.recoveryTeams.add(2),
);
root.registerEvent("fundRecovery", root.state.supplyFund.atLeast(12), fundRecovery, reconcileFundRecovery);

const deployRecovery = sequence(
  root.state.recoveryTeams.subtract(2),
  root.state.hazard.subtractClamped(10),
);
const reconcileDeployRecovery = sequence(
  root.state.recoveryTeams.subtractClamped(2),
  root.state.hazard.subtractClamped(10),
);
root.registerEvent("deployRecovery", root.state.recoveryTeams.atLeast(2), deployRecovery, reconcileDeployRecovery);

const recommissionRelay = sequence(
  root.state.supplyFund.subtract(10),
  root.state.relayPower.add(20),
);
const reconcileRecommissionRelay = sequence(
  root.state.supplyFund.subtractClamped(10),
  root.state.relayPower.add(20),
);
root.registerEvent("recommissionRelay", root.state.supplyFund.atLeast(10), recommissionRelay, reconcileRecommissionRelay);

const collectDonations = sequence(
  root.state.supplyFund.add(15),
  root.state.medicalReserve.add(8),
);
root.registerEvent("collectDonations", root.state.publicTrust.atLeast(20), collectDonations, collectDonations);

const deployMedics = sequence(
  root.state.medicalReserve.subtract(8),
  root.state.rescueSlots.add(3),
);
const reconcileDeployMedics = sequence(
  root.state.medicalReserve.subtractClamped(8),
  root.state.rescueSlots.add(3),
);
root.registerEvent("deployMedics", root.state.medicalReserve.atLeast(8), deployMedics, reconcileDeployMedics);

const dispatchRescue = sequence(
  root.state.rescueSlots.subtract(1),
  root.state.publicTrust.add(5),
);
const reconcileDispatchRescue = sequence(
  root.state.rescueSlots.subtractClamped(1),
  root.state.publicTrust.add(5),
);
root.registerEvent("dispatchRescue", root.state.rescueSlots.atLeast(1), dispatchRescue, reconcileDispatchRescue);

const publishWelfareReport = sequence(
  root.state.publicTrust.add(root.state.safeRoutes),
);
root.registerEvent("publishWelfareReport", root.state.safeRoutes.atLeast(0), publishWelfareReport, publishWelfareReport);

const refillDispatch = sequence(
  root.state.dispatchCredits.add(12),
);
root.registerEvent("refillDispatch", root.state.dispatchCredits.atLeast(0), refillDispatch, refillDispatch);

root.registerEvent("countRescue", root.state.questsRecorded.add(1));
root.registerEvent("countDelivery", root.state.suppliesDelivered.add(1));
root.registerEvent("openSanctuary", root.state.sanctuaryOpened.raise());

const player = new DeviceClass("player", {
  info: object({
    team: neighborhood.number({ min: 0, max: 7 }, setup.fromBundle("team")),
    recoverySkill: local.number({ min: 0, max: 10 }, setup.random.u32(4, 10)),
    baseCharge: local.number({ min: 0, max: 20 }, 10),
  }),
  state: object({
    energy: local.number({ min: 0, max: 100 }, 20),
    health: local.number({ min: 0, max: 100 }, 100),
    water: local.number({ min: 0, max: 100 }, 15),
    rations: local.number({ min: 0, max: 100 }, 10),
    kits: local.number({ min: 0, max: 100 }, 3),
    cells: local.number({ min: 0, max: 100 }, 8),
    salvage: local.number({ min: 0, max: 100 }, 0),
    maps: neighborhood.number({ min: 0, max: 100 }, 4),
    relayCharge: neighborhood.number({ min: 0, max: 100 }, 35),
    sharedRations: neighborhood.number({ min: 0, max: 100 }, 0),
    reputation: global.number(),
    reward: local.number(),
    cargoExported: global.number(),
    foodDelivered: global.number(),
    medicalDelivered: global.number(),
    hardwareDelivered: global.number(),
    questsCompleted: global.number(),
    tools: local.number({ min: 0, max: 100 }, 0),
    distressCalls: global.number({ min: 0, max: 1000 }, 0),
    recoveryMinutes: local.number({ min: 0, max: 1000 }, 0),
    trailNotes: neighborhood.number({ min: 0, max: 1000 }, 0),
    waterDelivered: global.number(),
    fuelDelivered: global.number(),
    clothDelivered: global.number(),
    sealsDelivered: global.number(),
    batteryDelivered: global.number(),
    rescuesFiled: global.GCounter(),
    teamRally: neighborhood.Flag(),
  }),
});

// A turn-in records the supplies already handed over. Each of the 21 manifest
// slots is reported in both the total and its corresponding inventory category.
const turnIn = event.capture({
  energyCost: event.u32(1, 12),
  inventory: event.list(21, event.u32(0, 10)),
  reputation: event.u32(0, 5),
  reward: event.u32(0, 20),
  bonus: random.list(3, random.u32(1, 4)),
});
const satisfyTurnIn = sequence(
  player.state.questsCompleted.add(1),
  player.state.reputation.add(turnIn.reputation),
  player.state.reward.add(turnIn.reward),
  player.state.reward.add(turnIn.bonus.at(0)),
  player.state.reward.add(turnIn.bonus.at(1)),
  player.state.reward.add(turnIn.bonus.at(2)),
  player.state.cargoExported.add(turnIn.inventory.at(0)),
  player.state.foodDelivered.add(turnIn.inventory.at(0)),
  player.state.cargoExported.add(turnIn.inventory.at(1)),
  player.state.foodDelivered.add(turnIn.inventory.at(1)),
  player.state.cargoExported.add(turnIn.inventory.at(2)),
  player.state.foodDelivered.add(turnIn.inventory.at(2)),
  player.state.cargoExported.add(turnIn.inventory.at(3)),
  player.state.foodDelivered.add(turnIn.inventory.at(3)),
  player.state.cargoExported.add(turnIn.inventory.at(4)),
  player.state.medicalDelivered.add(turnIn.inventory.at(4)),
  player.state.cargoExported.add(turnIn.inventory.at(5)),
  player.state.medicalDelivered.add(turnIn.inventory.at(5)),
  player.state.cargoExported.add(turnIn.inventory.at(6)),
  player.state.medicalDelivered.add(turnIn.inventory.at(6)),
  player.state.cargoExported.add(turnIn.inventory.at(7)),
  player.state.medicalDelivered.add(turnIn.inventory.at(7)),
  player.state.cargoExported.add(turnIn.inventory.at(8)),
  player.state.hardwareDelivered.add(turnIn.inventory.at(8)),
  player.state.cargoExported.add(turnIn.inventory.at(9)),
  player.state.hardwareDelivered.add(turnIn.inventory.at(9)),
  player.state.cargoExported.add(turnIn.inventory.at(10)),
  player.state.hardwareDelivered.add(turnIn.inventory.at(10)),
  player.state.cargoExported.add(turnIn.inventory.at(11)),
  player.state.hardwareDelivered.add(turnIn.inventory.at(11)),
  player.state.cargoExported.add(turnIn.inventory.at(12)),
  player.state.waterDelivered.add(turnIn.inventory.at(12)),
  player.state.cargoExported.add(turnIn.inventory.at(13)),
  player.state.waterDelivered.add(turnIn.inventory.at(13)),
  player.state.cargoExported.add(turnIn.inventory.at(14)),
  player.state.fuelDelivered.add(turnIn.inventory.at(14)),
  player.state.cargoExported.add(turnIn.inventory.at(15)),
  player.state.fuelDelivered.add(turnIn.inventory.at(15)),
  player.state.cargoExported.add(turnIn.inventory.at(16)),
  player.state.clothDelivered.add(turnIn.inventory.at(16)),
  player.state.cargoExported.add(turnIn.inventory.at(17)),
  player.state.clothDelivered.add(turnIn.inventory.at(17)),
  player.state.cargoExported.add(turnIn.inventory.at(18)),
  player.state.sealsDelivered.add(turnIn.inventory.at(18)),
  player.state.cargoExported.add(turnIn.inventory.at(19)),
  player.state.sealsDelivered.add(turnIn.inventory.at(19)),
  player.state.cargoExported.add(turnIn.inventory.at(20)),
  player.state.batteryDelivered.add(turnIn.inventory.at(20)),
);
player.registerEvent(
  "completeQuest", turnIn, player.state.energy.atLeast(turnIn.energyCost),
  sequence(player.state.energy.subtract(turnIn.energyCost), satisfyTurnIn),
  sequence(player.state.energy.subtractClamped(turnIn.energyCost), satisfyTurnIn),
);

const blackout = sequence(
  player.state.energy.subtractClamped(100),
);
player.registerEvent("blackout", player.state.energy.atLeast(0), blackout, blackout);

const recharge = sequence(
  player.state.energy.add(player.info.baseCharge),
);
player.registerEvent("recharge", player.state.energy.atLeast(0), recharge, recharge);

const useCell = sequence(
  player.state.cells.subtract(1),
  player.state.energy.add(25),
);
const reconcileUseCell = sequence(
  player.state.cells.subtractClamped(1),
  player.state.energy.add(25),
);
player.registerEvent("useCell", player.state.cells.atLeast(1), useCell, reconcileUseCell);

const surveyRoute = sequence(
  player.state.energy.subtract(6),
  player.state.maps.add(1),
  player.state.trailNotes.add(2),
);
const reconcileSurveyRoute = sequence(
  player.state.energy.subtractClamped(6),
  player.state.maps.add(1),
  player.state.trailNotes.add(2),
);
player.registerEvent("surveyRoute", player.state.energy.atLeast(6), surveyRoute, reconcileSurveyRoute);

const collectSalvage = sequence(
  player.state.energy.subtract(3),
  player.state.salvage.add(6),
);
const reconcileCollectSalvage = sequence(
  player.state.energy.subtractClamped(3),
  player.state.salvage.add(6),
);
player.registerEvent("collectSalvage", player.state.energy.atLeast(3), collectSalvage, reconcileCollectSalvage);

const craftTool = sequence(
  player.state.salvage.subtract(5),
  player.state.tools.add(1),
);
const reconcileCraftTool = sequence(
  player.state.salvage.subtractClamped(5),
  player.state.tools.add(1),
);
player.registerEvent("craftTool", player.state.salvage.atLeast(5), craftTool, reconcileCraftTool);

const repairRelay = sequence(
  player.state.tools.subtract(1),
  player.state.relayCharge.add(20),
);
const reconcileRepairRelay = sequence(
  player.state.tools.subtractClamped(1),
  player.state.relayCharge.add(20),
);
player.registerEvent("repairRelay", player.state.tools.atLeast(1), repairRelay, reconcileRepairRelay);

const sendDistressCall = sequence(
  player.state.relayCharge.subtract(8),
  player.state.distressCalls.add(1),
);
const reconcileSendDistressCall = sequence(
  player.state.relayCharge.subtractClamped(8),
  player.state.distressCalls.add(1),
);
player.registerEvent("sendDistressCall", player.state.relayCharge.atLeast(8), sendDistressCall, reconcileSendDistressCall);

const shareRations = sequence(
  player.state.rations.subtract(2),
  player.state.sharedRations.add(2),
);
const reconcileShareRations = sequence(
  player.state.rations.subtractClamped(2),
  player.state.sharedRations.add(2),
);
player.registerEvent("shareRations", player.state.rations.atLeast(2), shareRations, reconcileShareRations);

const buyRations = sequence(
  player.state.reward.subtract(4),
  player.state.rations.add(4),
);
const reconcileBuyRations = sequence(
  player.state.reward.subtractClamped(4),
  player.state.rations.add(4),
);
player.registerEvent("buyRations", player.state.reward.atLeast(4), buyRations, reconcileBuyRations);

const treatInjury = sequence(
  player.state.kits.subtract(1),
  player.state.health.add(20),
  player.state.recoveryMinutes.add(player.info.recoverySkill),
);
const reconcileTreatInjury = sequence(
  player.state.kits.subtractClamped(1),
  player.state.health.add(20),
  player.state.recoveryMinutes.add(player.info.recoverySkill),
);
player.registerEvent("treatInjury", player.state.kits.atLeast(1), treatInjury, reconcileTreatInjury);

const restAndHydrate = sequence(
  player.state.water.subtract(2),
  player.state.energy.add(12),
);
const reconcileRestAndHydrate = sequence(
  player.state.water.subtractClamped(2),
  player.state.energy.add(12),
);
player.registerEvent("restAndHydrate", player.state.water.atLeast(2), restAndHydrate, reconcileRestAndHydrate);

const roughCrossing = sequence(
  player.state.health.subtractClamped(12),
  player.state.water.subtractClamped(3),
);
player.registerEvent("roughCrossing", player.state.health.atLeast(0), roughCrossing, roughCrossing);

const tradeMaps = sequence(
  player.state.maps.subtract(2),
  player.state.reward.add(8),
);
const reconcileTradeMaps = sequence(
  player.state.maps.subtractClamped(2),
  player.state.reward.add(8),
);
player.registerEvent("tradeMaps", player.state.maps.atLeast(2), tradeMaps, reconcileTradeMaps);

player.registerEvent("recordQuest", root.state.questsRecorded.add(1));
player.registerEvent("fileRescue", player.state.rescuesFiled.add(1));
player.registerEvent("rallyTeam", player.state.teamRally.raise());

const station = new DeviceClass("station", {
  info: object({
    outpost: neighborhood.number({ min: 0, max: 15 }, setup.fromBundle("outpost")),
    generatorYield: local.number({ min: 0, max: 10 }, setup.random.u32(5, 10)),
  }),
  state: object({
    generatorFuel: local.number({ min: 0, max: 100 }, 20),
    storedEnergy: neighborhood.number({ min: 0, max: 100 }, 50),
    food: neighborhood.number({ min: 0, max: 1000 }, 30),
    water: neighborhood.number({ min: 0, max: 1000 }, 30),
    kits: neighborhood.number({ min: 0, max: 100 }, 10),
    patients: neighborhood.number({ min: 0, max: 100 }, 5),
    crew: neighborhood.number({ min: 0, max: 100 }, 8),
    salvage: local.number({ min: 0, max: 1000 }, 10),
    toolKits: local.number({ min: 0, max: 100 }, 2),
    storedMaps: neighborhood.number({ min: 0, max: 100 }, 8),
    signal: global.number({ min: 0, max: 100 }, 50),
    questSlots: neighborhood.number({ min: 0, max: 100 }, 8),
    fulfilledOrders: global.number({ min: 0, max: 1000 }, 0),
    referrals: global.GCounter(),
    relayActive: global.Flag(),
  }),
});

const receiveFuel = sequence(
  station.state.generatorFuel.add(12),
);
station.registerEvent("receiveFuel", station.state.generatorFuel.atLeast(0), receiveFuel, receiveFuel);

const runGenerator = sequence(
  station.state.generatorFuel.subtract(4),
  station.state.storedEnergy.add(station.info.generatorYield),
);
const reconcileRunGenerator = sequence(
  station.state.generatorFuel.subtractClamped(4),
  station.state.storedEnergy.add(station.info.generatorYield),
);
station.registerEvent("runGenerator", station.state.generatorFuel.atLeast(4), runGenerator, reconcileRunGenerator);

const distributeCell = sequence(
  station.state.storedEnergy.subtract(10),
  station.state.fulfilledOrders.add(1),
);
const reconcileDistributeCell = sequence(
  station.state.storedEnergy.subtractClamped(10),
  station.state.fulfilledOrders.add(1),
);
station.registerEvent("distributeCell", station.state.storedEnergy.atLeast(10), distributeCell, reconcileDistributeCell);

const takeInPatient = sequence(
  station.state.patients.add(1),
  station.state.crew.subtractClamped(1),
);
station.registerEvent("takeInPatient", station.state.patients.atLeast(0), takeInPatient, takeInPatient);

const dischargePatient = sequence(
  station.state.patients.subtract(1),
  station.state.crew.add(1),
);
const reconcileDischargePatient = sequence(
  station.state.patients.subtractClamped(1),
  station.state.crew.add(1),
);
station.registerEvent("dischargePatient", station.state.patients.atLeast(1), dischargePatient, reconcileDischargePatient);

const useMedicalKit = sequence(
  station.state.kits.subtract(1),
  station.state.fulfilledOrders.add(1),
);
const reconcileUseMedicalKit = sequence(
  station.state.kits.subtractClamped(1),
  station.state.fulfilledOrders.add(1),
);
station.registerEvent("useMedicalKit", station.state.kits.atLeast(1), useMedicalKit, reconcileUseMedicalKit);

const packRations = sequence(
  station.state.food.subtract(4),
  station.state.water.subtractClamped(4),
  station.state.fulfilledOrders.add(1),
);
const reconcilePackRations = sequence(
  station.state.food.subtractClamped(4),
  station.state.water.subtractClamped(4),
  station.state.fulfilledOrders.add(1),
);
station.registerEvent("packRations", station.state.food.atLeast(4), packRations, reconcilePackRations);

const assembleTools = sequence(
  station.state.salvage.subtract(5),
  station.state.toolKits.add(1),
);
const reconcileAssembleTools = sequence(
  station.state.salvage.subtractClamped(5),
  station.state.toolKits.add(1),
);
station.registerEvent("assembleTools", station.state.salvage.atLeast(5), assembleTools, reconcileAssembleTools);

const rebuildRelay = sequence(
  station.state.toolKits.subtract(1),
  station.state.signal.add(15),
);
const reconcileRebuildRelay = sequence(
  station.state.toolKits.subtractClamped(1),
  station.state.signal.add(15),
);
station.registerEvent("rebuildRelay", station.state.toolKits.atLeast(1), rebuildRelay, reconcileRebuildRelay);

const registerTask = sequence(
  station.state.storedMaps.subtract(2),
  station.state.questSlots.add(1),
);
const reconcileRegisterTask = sequence(
  station.state.storedMaps.subtractClamped(2),
  station.state.questSlots.add(1),
);
station.registerEvent("registerTask", station.state.storedMaps.atLeast(2), registerTask, reconcileRegisterTask);

const assignTask = sequence(
  station.state.questSlots.subtract(1),
  station.state.fulfilledOrders.add(1),
);
const reconcileAssignTask = sequence(
  station.state.questSlots.subtractClamped(1),
  station.state.fulfilledOrders.add(1),
);
station.registerEvent("assignTask", station.state.questSlots.atLeast(1), assignTask, reconcileAssignTask);

const relayInterference = sequence(
  station.state.signal.subtractClamped(15),
  station.state.storedEnergy.subtractClamped(5),
);
station.registerEvent("relayInterference", station.state.signal.atLeast(0), relayInterference, relayInterference);

station.registerEvent("fileReferral", station.state.referrals.add(1));
station.registerEvent("enableRelay", station.state.relayActive.raise());
station.registerEvent("recordSupplies", root.state.suppliesDelivered.add(1));

export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player, station] });
