import { defineGame, definePackage, deviceClass, literal, event, random, setup, Flag, Sum, number } from "../../authoring.js";

const game = defineGame({
  params: {
    chapter: setup.number({ min: 0, max: 15 }),
  },
  state: {
    local: {
      dispatchCredits: number({ min: 0, max: 1000 }, 60),
      rescueSlots: number({ min: 0, max: 100 }, 12),
      recoveryTeams: number({ min: 0, max: 100 }, 8),
      chapterDays: number({ min: 0, max: 1000 }, 0),
      hazard: number({ min: 0, max: 100 }, 0),
      safeRoutes: number({ min: 0, max: 100 }, 4),
      publicTrust: number({ min: 0, max: 100 }, 30),
      supplyFund: number({ min: 0, max: 1000 }, 100),
      relayPower: number({ min: 0, max: 100 }, 80),
      medicalReserve: number({ min: 0, max: 1000 }, 100),
    },
    global: {
      questsRecorded: Sum(),
      suppliesDelivered: Sum(),
      sanctuaryOpened: Flag(),
    },
  },
});

const advanceChapterDay = [
  game.state.local.chapterDays.add(1),
  game.state.local.supplyFund.add(6),
];
game.on("advanceChapterDay", advanceChapterDay);

const triggerBlackout = [
  game.state.local.relayPower.subtractClamped(35),
  game.state.local.hazard.add(15),
];
game.on("triggerBlackout", triggerBlackout);

const authorizeSafeRoute = [
  game.state.local.dispatchCredits.subtract(5),
  game.state.local.safeRoutes.add(1),
];
game.on("authorizeSafeRoute", authorizeSafeRoute).precondition(game.state.local.dispatchCredits.atLeast(5));

const routeClosure = [
  game.state.local.safeRoutes.subtractClamped(1),
  game.state.local.hazard.add(8),
];
game.on("routeClosure", routeClosure);

const fundRecovery = [
  game.state.local.supplyFund.subtract(12),
  game.state.local.recoveryTeams.add(2),
];
game.on("fundRecovery", fundRecovery).precondition(game.state.local.supplyFund.atLeast(12));

const deployRecovery = [
  game.state.local.recoveryTeams.subtract(2),
  game.state.local.hazard.subtractClamped(10),
];
game.on("deployRecovery", deployRecovery).precondition(game.state.local.recoveryTeams.atLeast(2));

const recommissionRelay = [
  game.state.local.supplyFund.subtract(10),
  game.state.local.relayPower.add(20),
];
game.on("recommissionRelay", recommissionRelay).precondition(game.state.local.supplyFund.atLeast(10));

const collectDonations = [
  game.state.local.supplyFund.add(15),
  game.state.local.medicalReserve.add(8),
];
game.on("collectDonations", collectDonations).precondition(game.state.local.publicTrust.atLeast(20));

const deployMedics = [
  game.state.local.medicalReserve.subtract(8),
  game.state.local.rescueSlots.add(3),
];
game.on("deployMedics", deployMedics).precondition(game.state.local.medicalReserve.atLeast(8));

const dispatchRescue = [
  game.state.local.rescueSlots.subtract(1),
  game.state.local.publicTrust.add(5),
];
game.on("dispatchRescue", dispatchRescue).precondition(game.state.local.rescueSlots.atLeast(1));

const publishWelfareReport = [
  game.state.local.publicTrust.add(game.state.local.safeRoutes),
];
game.on("publishWelfareReport", publishWelfareReport);

const refillDispatch = [
  game.state.local.dispatchCredits.add(12),
];
game.on("refillDispatch", refillDispatch);

const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 7 }),
    recoverySkill: setup.random.u32(4, 10),
    baseCharge: literal.number(10),
  },
  state: {
    local: {
      energy: number({ min: 0, max: 100 }, 20),
      health: number({ min: 0, max: 100 }, 100),
      water: number({ min: 0, max: 100 }, 15),
      rations: number({ min: 0, max: 100 }, 10),
      kits: number({ min: 0, max: 100 }, 3),
      cells: number({ min: 0, max: 100 }, 8),
      salvage: number({ min: 0, max: 100 }, 0),
      reward: number(),
      tools: number({ min: 0, max: 100 }, 0),
      recoveryMinutes: number({ min: 0, max: 1000 }, 0),
    },
    neighborhood: {
      maps: number({ min: 0, max: 100 }, 4),
      relayCharge: number({ min: 0, max: 100 }, 35),
      sharedRations: number({ min: 0, max: 100 }, 0),
      trailNotes: number({ min: 0, max: 1000 }, 0),
      teamRally: Flag(),
    },
    global: {
      reputation: number(),
      cargoExported: number(),
      foodDelivered: number(),
      medicalDelivered: number(),
      hardwareDelivered: number(),
      questsCompleted: number(),
      distressCalls: number({ min: 0, max: 1000 }, 0),
      waterDelivered: number(),
      fuelDelivered: number(),
      clothDelivered: number(),
      sealsDelivered: number(),
      batteryDelivered: number(),
      rescuesFiled: Sum(),
    },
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
  player.state.global.questsCompleted.add(1),
  player.state.global.reputation.add(turnIn.reputation),
  player.state.local.reward.add(turnIn.reward),
  player.state.local.reward.add(turnIn.bonus.at(0)),
  player.state.local.reward.add(turnIn.bonus.at(1)),
  player.state.local.reward.add(turnIn.bonus.at(2)),
  player.state.global.cargoExported.add(turnIn.inventory.at(0)),
  player.state.global.foodDelivered.add(turnIn.inventory.at(0)),
  player.state.global.cargoExported.add(turnIn.inventory.at(1)),
  player.state.global.foodDelivered.add(turnIn.inventory.at(1)),
  player.state.global.cargoExported.add(turnIn.inventory.at(2)),
  player.state.global.foodDelivered.add(turnIn.inventory.at(2)),
  player.state.global.cargoExported.add(turnIn.inventory.at(3)),
  player.state.global.foodDelivered.add(turnIn.inventory.at(3)),
  player.state.global.cargoExported.add(turnIn.inventory.at(4)),
  player.state.global.medicalDelivered.add(turnIn.inventory.at(4)),
  player.state.global.cargoExported.add(turnIn.inventory.at(5)),
  player.state.global.medicalDelivered.add(turnIn.inventory.at(5)),
  player.state.global.cargoExported.add(turnIn.inventory.at(6)),
  player.state.global.medicalDelivered.add(turnIn.inventory.at(6)),
  player.state.global.cargoExported.add(turnIn.inventory.at(7)),
  player.state.global.medicalDelivered.add(turnIn.inventory.at(7)),
  player.state.global.cargoExported.add(turnIn.inventory.at(8)),
  player.state.global.hardwareDelivered.add(turnIn.inventory.at(8)),
  player.state.global.cargoExported.add(turnIn.inventory.at(9)),
  player.state.global.hardwareDelivered.add(turnIn.inventory.at(9)),
  player.state.global.cargoExported.add(turnIn.inventory.at(10)),
  player.state.global.hardwareDelivered.add(turnIn.inventory.at(10)),
  player.state.global.cargoExported.add(turnIn.inventory.at(11)),
  player.state.global.hardwareDelivered.add(turnIn.inventory.at(11)),
  player.state.global.cargoExported.add(turnIn.inventory.at(12)),
  player.state.global.waterDelivered.add(turnIn.inventory.at(12)),
  player.state.global.cargoExported.add(turnIn.inventory.at(13)),
  player.state.global.waterDelivered.add(turnIn.inventory.at(13)),
  player.state.global.cargoExported.add(turnIn.inventory.at(14)),
  player.state.global.fuelDelivered.add(turnIn.inventory.at(14)),
  player.state.global.cargoExported.add(turnIn.inventory.at(15)),
  player.state.global.fuelDelivered.add(turnIn.inventory.at(15)),
  player.state.global.cargoExported.add(turnIn.inventory.at(16)),
  player.state.global.clothDelivered.add(turnIn.inventory.at(16)),
  player.state.global.cargoExported.add(turnIn.inventory.at(17)),
  player.state.global.clothDelivered.add(turnIn.inventory.at(17)),
  player.state.global.cargoExported.add(turnIn.inventory.at(18)),
  player.state.global.sealsDelivered.add(turnIn.inventory.at(18)),
  player.state.global.cargoExported.add(turnIn.inventory.at(19)),
  player.state.global.sealsDelivered.add(turnIn.inventory.at(19)),
  player.state.global.cargoExported.add(turnIn.inventory.at(20)),
  player.state.global.batteryDelivered.add(turnIn.inventory.at(20)),
];
player.on(turnIn, [player.state.local.energy.subtract(turnIn.energyCost), satisfyTurnIn])
  .precondition(player.state.local.energy.atLeast(turnIn.energyCost), [player.state.local.energy.subtractClamped(turnIn.energyCost), satisfyTurnIn]);

const blackout = [
  player.state.local.energy.subtractClamped(100),
];
player.on("blackout", blackout).precondition(player.state.local.energy.atLeast(0), blackout);

const recharge = [
  player.state.local.energy.add(player.params.baseCharge),
];
player.on("recharge", recharge).precondition(player.state.local.energy.atLeast(0), recharge);

const useCell = [
  player.state.local.cells.subtract(1),
  player.state.local.energy.add(25),
];
const reconcileUseCell = [
  player.state.local.cells.subtractClamped(1),
  player.state.local.energy.add(25),
];
player.on("useCell", useCell).precondition(player.state.local.cells.atLeast(1), reconcileUseCell);

const surveyRoute = [
  player.state.local.energy.subtract(6),
  player.state.neighborhood.maps.add(1),
  player.state.neighborhood.trailNotes.add(2),
];
const reconcileSurveyRoute = [
  player.state.local.energy.subtractClamped(6),
  player.state.neighborhood.maps.add(1),
  player.state.neighborhood.trailNotes.add(2),
];
player.on("surveyRoute", surveyRoute).precondition(player.state.local.energy.atLeast(6), reconcileSurveyRoute);

const collectSalvage = [
  player.state.local.energy.subtract(3),
  player.state.local.salvage.add(6),
];
const reconcileCollectSalvage = [
  player.state.local.energy.subtractClamped(3),
  player.state.local.salvage.add(6),
];
player.on("collectSalvage", collectSalvage).precondition(player.state.local.energy.atLeast(3), reconcileCollectSalvage);

const craftTool = [
  player.state.local.salvage.subtract(5),
  player.state.local.tools.add(1),
];
const reconcileCraftTool = [
  player.state.local.salvage.subtractClamped(5),
  player.state.local.tools.add(1),
];
player.on("craftTool", craftTool).precondition(player.state.local.salvage.atLeast(5), reconcileCraftTool);

const repairRelay = [
  player.state.local.tools.subtract(1),
  player.state.neighborhood.relayCharge.add(20),
];
const reconcileRepairRelay = [
  player.state.local.tools.subtractClamped(1),
  player.state.neighborhood.relayCharge.add(20),
];
player.on("repairRelay", repairRelay).precondition(player.state.local.tools.atLeast(1), reconcileRepairRelay);

const sendDistressCall = [
  player.state.neighborhood.relayCharge.subtract(8),
  player.state.global.distressCalls.add(1),
];
const reconcileSendDistressCall = [
  player.state.neighborhood.relayCharge.subtractClamped(8),
  player.state.global.distressCalls.add(1),
];
player.on("sendDistressCall", sendDistressCall)
  .precondition(player.state.neighborhood.relayCharge.atLeast(8), reconcileSendDistressCall);

const shareRations = [
  player.state.local.rations.subtract(2),
  player.state.neighborhood.sharedRations.add(2),
];
const reconcileShareRations = [
  player.state.local.rations.subtractClamped(2),
  player.state.neighborhood.sharedRations.add(2),
];
player.on("shareRations", shareRations).precondition(player.state.local.rations.atLeast(2), reconcileShareRations);

const buyRations = [
  player.state.local.reward.subtract(4),
  player.state.local.rations.add(4),
];
const reconcileBuyRations = [
  player.state.local.reward.subtractClamped(4),
  player.state.local.rations.add(4),
];
player.on("buyRations", buyRations).precondition(player.state.local.reward.atLeast(4), reconcileBuyRations);

const treatInjury = [
  player.state.local.kits.subtract(1),
  player.state.local.health.add(20),
  player.state.local.recoveryMinutes.add(player.params.recoverySkill),
];
const reconcileTreatInjury = [
  player.state.local.kits.subtractClamped(1),
  player.state.local.health.add(20),
  player.state.local.recoveryMinutes.add(player.params.recoverySkill),
];
player.on("treatInjury", treatInjury).precondition(player.state.local.kits.atLeast(1), reconcileTreatInjury);

const restAndHydrate = [
  player.state.local.water.subtract(2),
  player.state.local.energy.add(12),
];
const reconcileRestAndHydrate = [
  player.state.local.water.subtractClamped(2),
  player.state.local.energy.add(12),
];
player.on("restAndHydrate", restAndHydrate).precondition(player.state.local.water.atLeast(2), reconcileRestAndHydrate);

const roughCrossing = [
  player.state.local.health.subtractClamped(12),
  player.state.local.water.subtractClamped(3),
];
player.on("roughCrossing", roughCrossing).precondition(player.state.local.health.atLeast(0), roughCrossing);

const tradeMaps = [
  player.state.neighborhood.maps.subtract(2),
  player.state.local.reward.add(8),
];
const reconcileTradeMaps = [
  player.state.neighborhood.maps.subtractClamped(2),
  player.state.local.reward.add(8),
];
player.on("tradeMaps", tradeMaps).precondition(player.state.neighborhood.maps.atLeast(2), reconcileTradeMaps);

player.on("recordQuest", game.state.global.questsRecorded.add(1));
player.on("fileRescue", player.state.global.rescuesFiled.add(1)).precondition(player.state.global.rescuesFiled.atLeast(0), player.state.global.rescuesFiled.add(1));
player.on("rallyTeam", player.state.neighborhood.teamRally.raise()).precondition(player.state.neighborhood.teamRally.atLeast(0), player.state.neighborhood.teamRally.raise());

const station = deviceClass({
  name: "station",
  params: {
    outpost: setup.number({ min: 0, max: 15 }),
    generatorYield: setup.random.u32(5, 10),
  },
  state: {
    local: {
      generatorFuel: number({ min: 0, max: 100 }, 20),
      salvage: number({ min: 0, max: 1000 }, 10),
      toolKits: number({ min: 0, max: 100 }, 2),
    },
    neighborhood: {
      storedEnergy: number({ min: 0, max: 100 }, 50),
      food: number({ min: 0, max: 1000 }, 30),
      water: number({ min: 0, max: 1000 }, 30),
      kits: number({ min: 0, max: 100 }, 10),
      patients: number({ min: 0, max: 100 }, 5),
      crew: number({ min: 0, max: 100 }, 8),
      storedMaps: number({ min: 0, max: 100 }, 8),
      questSlots: number({ min: 0, max: 100 }, 8),
    },
    global: {
      signal: number({ min: 0, max: 100 }, 50),
      fulfilledOrders: number({ min: 0, max: 1000 }, 0),
      referrals: Sum(),
      relayActive: Flag(),
    },
  },
});

const receiveFuel = [
  station.state.local.generatorFuel.add(12),
];
station.on("receiveFuel", receiveFuel).precondition(station.state.local.generatorFuel.atLeast(0), receiveFuel);

const runGenerator = [
  station.state.local.generatorFuel.subtract(4),
  station.state.neighborhood.storedEnergy.add(station.params.generatorYield),
];
const reconcileRunGenerator = [
  station.state.local.generatorFuel.subtractClamped(4),
  station.state.neighborhood.storedEnergy.add(station.params.generatorYield),
];
station.on("runGenerator", runGenerator).precondition(station.state.local.generatorFuel.atLeast(4), reconcileRunGenerator);

const distributeCell = [
  station.state.neighborhood.storedEnergy.subtract(10),
  station.state.global.fulfilledOrders.add(1),
];
const reconcileDistributeCell = [
  station.state.neighborhood.storedEnergy.subtractClamped(10),
  station.state.global.fulfilledOrders.add(1),
];
station.on("distributeCell", distributeCell)
  .precondition(station.state.neighborhood.storedEnergy.atLeast(10), reconcileDistributeCell);

const takeInPatient = [
  station.state.neighborhood.patients.add(1),
  station.state.neighborhood.crew.subtractClamped(1),
];
station.on("takeInPatient", takeInPatient).precondition(station.state.neighborhood.patients.atLeast(0), takeInPatient);

const dischargePatient = [
  station.state.neighborhood.patients.subtract(1),
  station.state.neighborhood.crew.add(1),
];
const reconcileDischargePatient = [
  station.state.neighborhood.patients.subtractClamped(1),
  station.state.neighborhood.crew.add(1),
];
station.on("dischargePatient", dischargePatient)
  .precondition(station.state.neighborhood.patients.atLeast(1), reconcileDischargePatient);

const useMedicalKit = [
  station.state.neighborhood.kits.subtract(1),
  station.state.global.fulfilledOrders.add(1),
];
const reconcileUseMedicalKit = [
  station.state.neighborhood.kits.subtractClamped(1),
  station.state.global.fulfilledOrders.add(1),
];
station.on("useMedicalKit", useMedicalKit).precondition(station.state.neighborhood.kits.atLeast(1), reconcileUseMedicalKit);

const packRations = [
  station.state.neighborhood.food.subtract(4),
  station.state.neighborhood.water.subtractClamped(4),
  station.state.global.fulfilledOrders.add(1),
];
const reconcilePackRations = [
  station.state.neighborhood.food.subtractClamped(4),
  station.state.neighborhood.water.subtractClamped(4),
  station.state.global.fulfilledOrders.add(1),
];
station.on("packRations", packRations).precondition(station.state.neighborhood.food.atLeast(4), reconcilePackRations);

const assembleTools = [
  station.state.local.salvage.subtract(5),
  station.state.local.toolKits.add(1),
];
const reconcileAssembleTools = [
  station.state.local.salvage.subtractClamped(5),
  station.state.local.toolKits.add(1),
];
station.on("assembleTools", assembleTools).precondition(station.state.local.salvage.atLeast(5), reconcileAssembleTools);

const rebuildRelay = [
  station.state.local.toolKits.subtract(1),
  station.state.global.signal.add(15),
];
const reconcileRebuildRelay = [
  station.state.local.toolKits.subtractClamped(1),
  station.state.global.signal.add(15),
];
station.on("rebuildRelay", rebuildRelay).precondition(station.state.local.toolKits.atLeast(1), reconcileRebuildRelay);

const registerTask = [
  station.state.neighborhood.storedMaps.subtract(2),
  station.state.neighborhood.questSlots.add(1),
];
const reconcileRegisterTask = [
  station.state.neighborhood.storedMaps.subtractClamped(2),
  station.state.neighborhood.questSlots.add(1),
];
station.on("registerTask", registerTask).precondition(station.state.neighborhood.storedMaps.atLeast(2), reconcileRegisterTask);

const assignTask = [
  station.state.neighborhood.questSlots.subtract(1),
  station.state.global.fulfilledOrders.add(1),
];
const reconcileAssignTask = [
  station.state.neighborhood.questSlots.subtractClamped(1),
  station.state.global.fulfilledOrders.add(1),
];
station.on("assignTask", assignTask).precondition(station.state.neighborhood.questSlots.atLeast(1), reconcileAssignTask);

const relayInterference = [
  station.state.global.signal.subtractClamped(15),
  station.state.neighborhood.storedEnergy.subtractClamped(5),
];
station.on("relayInterference", relayInterference).precondition(station.state.global.signal.atLeast(0), relayInterference);

station.on("fileReferral", station.state.global.referrals.add(1)).precondition(station.state.global.referrals.atLeast(0), station.state.global.referrals.add(1));
station.on("enableRelay", station.state.global.relayActive.raise()).precondition(station.state.global.relayActive.atLeast(0), station.state.global.relayActive.raise());
station.on("recordSupplies", game.state.global.suppliesDelivered.add(1));

player.on("openSanctuary", game.state.global.sanctuaryOpened.raise());

export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player, station] });
