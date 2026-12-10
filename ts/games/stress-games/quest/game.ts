import {
  definePackage, deviceClass, literal, environment, event, global, local, neighborhood, random, setup,
} from "../../authoring.js";

const root = deviceClass({
  name: "root", singleton: true,
  params: {
    chapter: setup.number({ min: 0, max: 15 }),
  },
  state: {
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
  },
});

const advanceChapterDay = [
  root.state.chapterDays.add(1),
  root.state.supplyFund.add(6),
];
root.on("advanceChapterDay", advanceChapterDay).precondition(root.state.chapterDays.atLeast(0), advanceChapterDay);

const triggerBlackout = [
  root.state.relayPower.subtractClamped(35),
  root.state.hazard.add(15),
];
root.on("triggerBlackout", triggerBlackout).precondition(root.state.relayPower.atLeast(0), triggerBlackout);

const authorizeSafeRoute = [
  root.state.dispatchCredits.subtract(5),
  root.state.safeRoutes.add(1),
];
const reconcileAuthorizeSafeRoute = [
  root.state.dispatchCredits.subtractClamped(5),
  root.state.safeRoutes.add(1),
];
root.on("authorizeSafeRoute", authorizeSafeRoute)
  .precondition(root.state.dispatchCredits.atLeast(5), reconcileAuthorizeSafeRoute);

const routeClosure = [
  root.state.safeRoutes.subtractClamped(1),
  root.state.hazard.add(8),
];
root.on("routeClosure", routeClosure).precondition(root.state.safeRoutes.atLeast(0), routeClosure);

const fundRecovery = [
  root.state.supplyFund.subtract(12),
  root.state.recoveryTeams.add(2),
];
const reconcileFundRecovery = [
  root.state.supplyFund.subtractClamped(12),
  root.state.recoveryTeams.add(2),
];
root.on("fundRecovery", fundRecovery).precondition(root.state.supplyFund.atLeast(12), reconcileFundRecovery);

const deployRecovery = [
  root.state.recoveryTeams.subtract(2),
  root.state.hazard.subtractClamped(10),
];
const reconcileDeployRecovery = [
  root.state.recoveryTeams.subtractClamped(2),
  root.state.hazard.subtractClamped(10),
];
root.on("deployRecovery", deployRecovery).precondition(root.state.recoveryTeams.atLeast(2), reconcileDeployRecovery);

const recommissionRelay = [
  root.state.supplyFund.subtract(10),
  root.state.relayPower.add(20),
];
const reconcileRecommissionRelay = [
  root.state.supplyFund.subtractClamped(10),
  root.state.relayPower.add(20),
];
root.on("recommissionRelay", recommissionRelay)
  .precondition(root.state.supplyFund.atLeast(10), reconcileRecommissionRelay);

const collectDonations = [
  root.state.supplyFund.add(15),
  root.state.medicalReserve.add(8),
];
root.on("collectDonations", collectDonations).precondition(root.state.publicTrust.atLeast(20), collectDonations);

const deployMedics = [
  root.state.medicalReserve.subtract(8),
  root.state.rescueSlots.add(3),
];
const reconcileDeployMedics = [
  root.state.medicalReserve.subtractClamped(8),
  root.state.rescueSlots.add(3),
];
root.on("deployMedics", deployMedics).precondition(root.state.medicalReserve.atLeast(8), reconcileDeployMedics);

const dispatchRescue = [
  root.state.rescueSlots.subtract(1),
  root.state.publicTrust.add(5),
];
const reconcileDispatchRescue = [
  root.state.rescueSlots.subtractClamped(1),
  root.state.publicTrust.add(5),
];
root.on("dispatchRescue", dispatchRescue).precondition(root.state.rescueSlots.atLeast(1), reconcileDispatchRescue);

const publishWelfareReport = [
  root.state.publicTrust.add(root.state.safeRoutes),
];
root.on("publishWelfareReport", publishWelfareReport)
  .precondition(root.state.safeRoutes.atLeast(0), publishWelfareReport);

const refillDispatch = [
  root.state.dispatchCredits.add(12),
];
root.on("refillDispatch", refillDispatch).precondition(root.state.dispatchCredits.atLeast(0), refillDispatch);

root.on("countRescue", root.state.questsRecorded.add(1));
root.on("countDelivery", root.state.suppliesDelivered.add(1));
root.on("openSanctuary", root.state.sanctuaryOpened.raise());

const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 7 }),
    recoverySkill: setup.random.u32(4, 10),
    baseCharge: literal.number(10),
  },
  state: {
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
  },
});

// A turn-in records the supplies already handed over. Each of the 21 manifest
// slots is reported in both the total and its corresponding inventory category.
const turnIn = player.input("completeQuest", {
  energyCost: event.u32(1, 12),
  inventory: event.list(21, event.u32(0, 10)),
  reputation: event.u32(0, 5),
  reward: event.u32(0, 20),
  bonus: random.list(3, random.u32(1, 4)),
});
const satisfyTurnIn = [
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
];
player.on(turnIn, [player.state.energy.subtract(turnIn.energyCost), satisfyTurnIn])
  .precondition(player.state.energy.atLeast(turnIn.energyCost), [player.state.energy.subtractClamped(turnIn.energyCost), satisfyTurnIn]);

const blackout = [
  player.state.energy.subtractClamped(100),
];
player.on("blackout", blackout).precondition(player.state.energy.atLeast(0), blackout);

const recharge = [
  player.state.energy.add(player.params.baseCharge),
];
player.on("recharge", recharge).precondition(player.state.energy.atLeast(0), recharge);

const useCell = [
  player.state.cells.subtract(1),
  player.state.energy.add(25),
];
const reconcileUseCell = [
  player.state.cells.subtractClamped(1),
  player.state.energy.add(25),
];
player.on("useCell", useCell).precondition(player.state.cells.atLeast(1), reconcileUseCell);

const surveyRoute = [
  player.state.energy.subtract(6),
  player.state.maps.add(1),
  player.state.trailNotes.add(2),
];
const reconcileSurveyRoute = [
  player.state.energy.subtractClamped(6),
  player.state.maps.add(1),
  player.state.trailNotes.add(2),
];
player.on("surveyRoute", surveyRoute).precondition(player.state.energy.atLeast(6), reconcileSurveyRoute);

const collectSalvage = [
  player.state.energy.subtract(3),
  player.state.salvage.add(6),
];
const reconcileCollectSalvage = [
  player.state.energy.subtractClamped(3),
  player.state.salvage.add(6),
];
player.on("collectSalvage", collectSalvage).precondition(player.state.energy.atLeast(3), reconcileCollectSalvage);

const craftTool = [
  player.state.salvage.subtract(5),
  player.state.tools.add(1),
];
const reconcileCraftTool = [
  player.state.salvage.subtractClamped(5),
  player.state.tools.add(1),
];
player.on("craftTool", craftTool).precondition(player.state.salvage.atLeast(5), reconcileCraftTool);

const repairRelay = [
  player.state.tools.subtract(1),
  player.state.relayCharge.add(20),
];
const reconcileRepairRelay = [
  player.state.tools.subtractClamped(1),
  player.state.relayCharge.add(20),
];
player.on("repairRelay", repairRelay).precondition(player.state.tools.atLeast(1), reconcileRepairRelay);

const sendDistressCall = [
  player.state.relayCharge.subtract(8),
  player.state.distressCalls.add(1),
];
const reconcileSendDistressCall = [
  player.state.relayCharge.subtractClamped(8),
  player.state.distressCalls.add(1),
];
player.on("sendDistressCall", sendDistressCall)
  .precondition(player.state.relayCharge.atLeast(8), reconcileSendDistressCall);

const shareRations = [
  player.state.rations.subtract(2),
  player.state.sharedRations.add(2),
];
const reconcileShareRations = [
  player.state.rations.subtractClamped(2),
  player.state.sharedRations.add(2),
];
player.on("shareRations", shareRations).precondition(player.state.rations.atLeast(2), reconcileShareRations);

const buyRations = [
  player.state.reward.subtract(4),
  player.state.rations.add(4),
];
const reconcileBuyRations = [
  player.state.reward.subtractClamped(4),
  player.state.rations.add(4),
];
player.on("buyRations", buyRations).precondition(player.state.reward.atLeast(4), reconcileBuyRations);

const treatInjury = [
  player.state.kits.subtract(1),
  player.state.health.add(20),
  player.state.recoveryMinutes.add(player.params.recoverySkill),
];
const reconcileTreatInjury = [
  player.state.kits.subtractClamped(1),
  player.state.health.add(20),
  player.state.recoveryMinutes.add(player.params.recoverySkill),
];
player.on("treatInjury", treatInjury).precondition(player.state.kits.atLeast(1), reconcileTreatInjury);

const restAndHydrate = [
  player.state.water.subtract(2),
  player.state.energy.add(12),
];
const reconcileRestAndHydrate = [
  player.state.water.subtractClamped(2),
  player.state.energy.add(12),
];
player.on("restAndHydrate", restAndHydrate).precondition(player.state.water.atLeast(2), reconcileRestAndHydrate);

const roughCrossing = [
  player.state.health.subtractClamped(12),
  player.state.water.subtractClamped(3),
];
player.on("roughCrossing", roughCrossing).precondition(player.state.health.atLeast(0), roughCrossing);

const tradeMaps = [
  player.state.maps.subtract(2),
  player.state.reward.add(8),
];
const reconcileTradeMaps = [
  player.state.maps.subtractClamped(2),
  player.state.reward.add(8),
];
player.on("tradeMaps", tradeMaps).precondition(player.state.maps.atLeast(2), reconcileTradeMaps);

player.on("recordQuest", root.state.questsRecorded.add(1));
player.on("fileRescue", player.state.rescuesFiled.add(1));
player.on("rallyTeam", player.state.teamRally.raise());

const station = deviceClass({
  name: "station",
  params: {
    outpost: setup.number({ min: 0, max: 15 }),
    generatorYield: setup.random.u32(5, 10),
  },
  state: {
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
  },
});

const receiveFuel = [
  station.state.generatorFuel.add(12),
];
station.on("receiveFuel", receiveFuel).precondition(station.state.generatorFuel.atLeast(0), receiveFuel);

const runGenerator = [
  station.state.generatorFuel.subtract(4),
  station.state.storedEnergy.add(station.params.generatorYield),
];
const reconcileRunGenerator = [
  station.state.generatorFuel.subtractClamped(4),
  station.state.storedEnergy.add(station.params.generatorYield),
];
station.on("runGenerator", runGenerator).precondition(station.state.generatorFuel.atLeast(4), reconcileRunGenerator);

const distributeCell = [
  station.state.storedEnergy.subtract(10),
  station.state.fulfilledOrders.add(1),
];
const reconcileDistributeCell = [
  station.state.storedEnergy.subtractClamped(10),
  station.state.fulfilledOrders.add(1),
];
station.on("distributeCell", distributeCell)
  .precondition(station.state.storedEnergy.atLeast(10), reconcileDistributeCell);

const takeInPatient = [
  station.state.patients.add(1),
  station.state.crew.subtractClamped(1),
];
station.on("takeInPatient", takeInPatient).precondition(station.state.patients.atLeast(0), takeInPatient);

const dischargePatient = [
  station.state.patients.subtract(1),
  station.state.crew.add(1),
];
const reconcileDischargePatient = [
  station.state.patients.subtractClamped(1),
  station.state.crew.add(1),
];
station.on("dischargePatient", dischargePatient)
  .precondition(station.state.patients.atLeast(1), reconcileDischargePatient);

const useMedicalKit = [
  station.state.kits.subtract(1),
  station.state.fulfilledOrders.add(1),
];
const reconcileUseMedicalKit = [
  station.state.kits.subtractClamped(1),
  station.state.fulfilledOrders.add(1),
];
station.on("useMedicalKit", useMedicalKit).precondition(station.state.kits.atLeast(1), reconcileUseMedicalKit);

const packRations = [
  station.state.food.subtract(4),
  station.state.water.subtractClamped(4),
  station.state.fulfilledOrders.add(1),
];
const reconcilePackRations = [
  station.state.food.subtractClamped(4),
  station.state.water.subtractClamped(4),
  station.state.fulfilledOrders.add(1),
];
station.on("packRations", packRations).precondition(station.state.food.atLeast(4), reconcilePackRations);

const assembleTools = [
  station.state.salvage.subtract(5),
  station.state.toolKits.add(1),
];
const reconcileAssembleTools = [
  station.state.salvage.subtractClamped(5),
  station.state.toolKits.add(1),
];
station.on("assembleTools", assembleTools).precondition(station.state.salvage.atLeast(5), reconcileAssembleTools);

const rebuildRelay = [
  station.state.toolKits.subtract(1),
  station.state.signal.add(15),
];
const reconcileRebuildRelay = [
  station.state.toolKits.subtractClamped(1),
  station.state.signal.add(15),
];
station.on("rebuildRelay", rebuildRelay).precondition(station.state.toolKits.atLeast(1), reconcileRebuildRelay);

const registerTask = [
  station.state.storedMaps.subtract(2),
  station.state.questSlots.add(1),
];
const reconcileRegisterTask = [
  station.state.storedMaps.subtractClamped(2),
  station.state.questSlots.add(1),
];
station.on("registerTask", registerTask).precondition(station.state.storedMaps.atLeast(2), reconcileRegisterTask);

const assignTask = [
  station.state.questSlots.subtract(1),
  station.state.fulfilledOrders.add(1),
];
const reconcileAssignTask = [
  station.state.questSlots.subtractClamped(1),
  station.state.fulfilledOrders.add(1),
];
station.on("assignTask", assignTask).precondition(station.state.questSlots.atLeast(1), reconcileAssignTask);

const relayInterference = [
  station.state.signal.subtractClamped(15),
  station.state.storedEnergy.subtractClamped(5),
];
station.on("relayInterference", relayInterference).precondition(station.state.signal.atLeast(0), relayInterference);

station.on("fileReferral", station.state.referrals.add(1));
station.on("enableRelay", station.state.relayActive.raise());
station.on("recordSupplies", root.state.suppliesDelivered.add(1));

export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player, station] });
