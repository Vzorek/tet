import { defineGame, definePackage, deviceClass, event, random, setup, Flag, Sum, number } from "../../authoring.js";

const game = defineGame({
  params: {
    season: setup.number({ min: 0, max: 15 }),
  },
  state: {
    local: {
      infrastructureFunds: number({ min: 0, max: 1000 }, 60),
      patrolCoverage: number({ min: 0, max: 100 }, 20),
      marketDemand: number({ min: 0, max: 100 }, 50),
      tariff: number({ min: 0, max: 100 }, 10),
      renewableOutput: number({ min: 0, max: 100 }, 50),
      gridStorage: number({ min: 0, max: 1000 }, 100),
      emergencyReserve: number({ min: 0, max: 1000 }, 70),
      roadsMaintained: number({ min: 0, max: 100 }, 0),
      productionDays: number({ min: 0, max: 1000 }, 0),
      hazardLevel: number({ min: 0, max: 100 }, 0),
    },
    global: {
      shipmentsDelivered: Sum(),
      districtsSurveyed: Sum(),
      railLinkOpen: Flag(),
    },
  },
});

const increaseDemand = [
  game.state.local.marketDemand.add(8),
  game.state.local.tariff.add(2),
];
game.on("increaseDemand", increaseDemand);

const marketSlump = [
  game.state.local.marketDemand.subtractClamped(15),
  game.state.local.tariff.subtractClamped(2),
];
game.on("marketSlump", marketSlump);

const advanceProductionDay = [
  game.state.local.productionDays.add(1),
  game.state.local.gridStorage.add(game.state.local.renewableOutput),
];
game.on("advanceProductionDay", advanceProductionDay);

const cloudCover = [
  game.state.local.renewableOutput.subtractClamped(15),
];
game.on("cloudCover", cloudCover);

const sunBreak = [
  game.state.local.renewableOutput.add(20),
];
game.on("sunBreak", sunBreak);

const allocateGridPower = [
  game.state.local.gridStorage.subtract(40),
  game.state.local.emergencyReserve.add(40),
];
game.on("allocateGridPower", allocateGridPower).precondition(game.state.local.gridStorage.atLeast(40));

const mobilizePatrol = [
  game.state.local.emergencyReserve.subtract(10),
  game.state.local.patrolCoverage.add(15),
];
game.on("mobilizePatrol", mobilizePatrol).precondition(game.state.local.emergencyReserve.atLeast(10));

const floodRailYard = [
  game.state.local.hazardLevel.add(25),
  game.state.local.roadsMaintained.subtractClamped(3),
];
game.on("floodRailYard", floodRailYard);

const fundRoadRepair = [
  game.state.local.infrastructureFunds.subtract(15),
  game.state.local.roadsMaintained.add(3),
];
game.on("fundRoadRepair", fundRoadRepair).precondition(game.state.local.infrastructureFunds.atLeast(15));

const collectTariffs = [
  game.state.local.infrastructureFunds.add(game.state.local.tariff),
];
game.on("collectTariffs", collectTariffs);

const dispatchEmergencyPower = [
  game.state.local.emergencyReserve.subtract(20),
  game.state.local.hazardLevel.subtractClamped(20),
];
game.on("dispatchEmergencyPower", dispatchEmergencyPower).precondition(game.state.local.emergencyReserve.atLeast(20));

const conservePower = [
  game.state.local.renewableOutput.add(10),
  game.state.local.patrolCoverage.subtractClamped(4),
];
game.on("conservePower", conservePower);

const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 7 }),
    miningYield: setup.random.u32(4, 10),
  },
  state: {
    local: {
      ore: number({ min: 0, max: 1000 }, 8),
      stone: number({ min: 0, max: 1000 }, 0),
      diesel: number({ min: 0, max: 100 }, 20),
      repairKits: number({ min: 0, max: 100 }, 3),
      machineParts: number({ min: 0, max: 100 }, 0),
      vehicleWear: number({ min: 0, max: 100 }, 0),
      surveySupplies: number({ min: 0, max: 100 }, 10),
    },
    neighborhood: {
      surveyMarkers: number({ min: 0, max: 100 }, 0),
      claimStrength: number({ min: 0, max: 100 }, 0),
      patrolHours: number({ min: 0, max: 100 }, 0),
      baseEstablished: Flag(),
    },
    global: {
      contractCredits: number({ min: 0, max: 1000 }, 0),
      haulUnits: number({ min: 0, max: 1000 }, 0),
      depotsServiced: number({ min: 0, max: 1000 }, 0),
      surveysFiled: Sum(),
    },
  },
});

const mineOre = [
  player.state.local.diesel.subtract(4),
  player.state.local.ore.add(player.params.miningYield),
  player.state.local.vehicleWear.add(3),
];
const reconcileMineOre = [
  player.state.local.diesel.subtractClamped(4),
  player.state.local.ore.add(player.params.miningYield),
  player.state.local.vehicleWear.add(3),
];
player.on("mineOre", mineOre).precondition(player.state.local.diesel.atLeast(4), reconcileMineOre);

const quarryStone = [
  player.state.local.diesel.subtract(3),
  player.state.local.stone.add(8),
  player.state.local.vehicleWear.add(2),
];
const reconcileQuarryStone = [
  player.state.local.diesel.subtractClamped(3),
  player.state.local.stone.add(8),
  player.state.local.vehicleWear.add(2),
];
player.on("quarryStone", quarryStone).precondition(player.state.local.diesel.atLeast(3), reconcileQuarryStone);

const buyDiesel = [
  player.state.global.contractCredits.subtract(5),
  player.state.local.diesel.add(15),
];
const reconcileBuyDiesel = [
  player.state.global.contractCredits.subtractClamped(5),
  player.state.local.diesel.add(15),
];
player.on("buyDiesel", buyDiesel).precondition(player.state.global.contractCredits.atLeast(5), reconcileBuyDiesel);

const haulOre = [
  player.state.local.ore.subtract(6),
  player.state.global.haulUnits.add(6),
  player.state.global.contractCredits.add(8),
];
const reconcileHaulOre = [
  player.state.local.ore.subtractClamped(6),
  player.state.global.haulUnits.add(6),
  player.state.global.contractCredits.add(8),
];
player.on("haulOre", haulOre).precondition(player.state.local.ore.atLeast(6), reconcileHaulOre);

const reinforceDepot = [
  player.state.local.stone.subtract(8),
  player.state.neighborhood.claimStrength.add(12),
  player.state.global.depotsServiced.add(1),
];
const reconcileReinforceDepot = [
  player.state.local.stone.subtractClamped(8),
  player.state.neighborhood.claimStrength.add(12),
  player.state.global.depotsServiced.add(1),
];
player.on("reinforceDepot", reinforceDepot).precondition(player.state.local.stone.atLeast(8), reconcileReinforceDepot);

const repairVehicle = [
  player.state.local.repairKits.subtract(1),
  player.state.local.vehicleWear.subtractClamped(30),
];
const reconcileRepairVehicle = [
  player.state.local.repairKits.subtractClamped(1),
  player.state.local.vehicleWear.subtractClamped(30),
];
player.on("repairVehicle", repairVehicle).precondition(player.state.local.repairKits.atLeast(1), reconcileRepairVehicle);

const orderParts = [
  player.state.global.contractCredits.subtract(8),
  player.state.local.machineParts.add(4),
];
const reconcileOrderParts = [
  player.state.global.contractCredits.subtractClamped(8),
  player.state.local.machineParts.add(4),
];
player.on("orderParts", orderParts).precondition(player.state.global.contractCredits.atLeast(8), reconcileOrderParts);

const assembleRepairKit = [
  player.state.local.machineParts.subtract(2),
  player.state.local.repairKits.add(1),
];
const reconcileAssembleRepairKit = [
  player.state.local.machineParts.subtractClamped(2),
  player.state.local.repairKits.add(1),
];
player.on("assembleRepairKit", assembleRepairKit)
  .precondition(player.state.local.machineParts.atLeast(2), reconcileAssembleRepairKit);

const deploySurveyMarkers = [
  player.state.local.surveySupplies.subtract(2),
  player.state.neighborhood.surveyMarkers.add(3),
];
const reconcileDeploySurveyMarkers = [
  player.state.local.surveySupplies.subtractClamped(2),
  player.state.neighborhood.surveyMarkers.add(3),
];
player.on("deploySurveyMarkers", deploySurveyMarkers)
  .precondition(player.state.local.surveySupplies.atLeast(2), reconcileDeploySurveyMarkers);

const registerClaim = [
  player.state.neighborhood.surveyMarkers.subtract(3),
  player.state.neighborhood.claimStrength.add(15),
];
const reconcileRegisterClaim = [
  player.state.neighborhood.surveyMarkers.subtractClamped(3),
  player.state.neighborhood.claimStrength.add(15),
];
player.on("registerClaim", registerClaim).precondition(player.state.neighborhood.surveyMarkers.atLeast(3), reconcileRegisterClaim);

const patrolClaim = [
  player.state.local.diesel.subtract(2),
  player.state.neighborhood.patrolHours.add(2),
];
const reconcilePatrolClaim = [
  player.state.local.diesel.subtractClamped(2),
  player.state.neighborhood.patrolHours.add(2),
];
player.on("patrolClaim", patrolClaim).precondition(player.state.local.diesel.atLeast(2), reconcilePatrolClaim);

const raidLoss = [
  player.state.neighborhood.claimStrength.subtractClamped(20),
  player.state.local.surveySupplies.subtractClamped(2),
];
player.on("raidLoss", raidLoss).precondition(player.state.neighborhood.claimStrength.atLeast(0), raidLoss);

player.on("fileSurvey", player.state.global.surveysFiled.add(1)).precondition(player.state.global.surveysFiled.atLeast(0), player.state.global.surveysFiled.add(1));
player.on("reportDistrict", game.state.global.districtsSurveyed.add(1));
player.on("establishBase", player.state.neighborhood.baseEstablished.raise()).precondition(player.state.neighborhood.baseEstablished.atLeast(0), player.state.neighborhood.baseEstablished.raise());

const station = deviceClass({
  name: "station",
  params: {
    district: setup.number({ min: 0, max: 15 }),
    salvageYield: setup.random.u32(2, 5),
  },
  state: {
    local: {
      ore: number(16),
      energy: number({ min: 0, max: 100 }, 80),
      coolant: number({ min: 0, max: 100 }, 12),
      scrap: number({ min: 0, max: 1000 }, 10),
      spareParts: number({ min: 0, max: 100 }, 4),
      wear: number({ min: 0, max: 100 }, 0),
    },
    neighborhood: {
      assemblyLines: number({ min: 0, max: 50 }, 2),
      dockSlots: number({ min: 0, max: 100 }, 6),
    },
    global: {
      components: number(),
      finishedMachines: number({ min: 0, max: 1000 }, 0),
      exportedMachines: number({ min: 0, max: 1000 }, 0),
      supplyContracts: number({ min: 0, max: 1000 }, 0),
      productionRuns: Sum(),
      railDepotReady: Flag(),
    },
  },
});

const recipe = station.input("fabricate", {
  recipeOre: event.u32(1, 16),
  shipment: event.list(2, event.u32(0, 10)),
  bonus: random.u32(1, 3),
});
const fabricatedComponents = [
  station.state.global.components.add(recipe.shipment.at(0)),
  station.state.global.components.add(recipe.shipment.at(1)),
  station.state.global.components.add(recipe.bonus),
];
station.on(recipe, [station.state.local.ore.subtract(recipe.recipeOre), fabricatedComponents])
  .precondition(station.state.local.ore.atLeast(recipe.recipeOre), [station.state.local.ore.subtractClamped(recipe.recipeOre), fabricatedComponents]);

const seizeOre = [
  station.state.local.ore.set(0),
];
station.on("seizeOre", seizeOre).precondition(station.state.local.ore.atLeast(0), seizeOre);

const receiveOre = [
  station.state.local.ore.add(10),
];
station.on("receiveOre", receiveOre).precondition(station.state.local.ore.atLeast(0), receiveOre);

const receiveCoolant = [
  station.state.local.coolant.add(8),
];
station.on("receiveCoolant", receiveCoolant).precondition(station.state.local.coolant.atLeast(0), receiveCoolant);

const coolMachinery = [
  station.state.local.coolant.subtract(3),
  station.state.local.wear.subtractClamped(12),
];
const reconcileCoolMachinery = [
  station.state.local.coolant.subtractClamped(3),
  station.state.local.wear.subtractClamped(12),
];
station.on("coolMachinery", coolMachinery).precondition(station.state.local.coolant.atLeast(3), reconcileCoolMachinery);

const restoreEnergy = [
  station.state.local.energy.add(20),
];
station.on("restoreEnergy", restoreEnergy).precondition(station.state.local.energy.atLeast(0), restoreEnergy);

const machineParts = [
  station.state.local.energy.subtract(10),
  station.state.local.scrap.subtractClamped(3),
  station.state.local.spareParts.add(station.params.salvageYield),
];
const reconcileMachineParts = [
  station.state.local.energy.subtractClamped(10),
  station.state.local.scrap.subtractClamped(3),
  station.state.local.spareParts.add(station.params.salvageYield),
];
station.on("machineParts", machineParts).precondition(station.state.local.energy.atLeast(10), reconcileMachineParts);

const repairLine = [
  station.state.local.spareParts.subtract(4),
  station.state.neighborhood.assemblyLines.add(1),
  station.state.local.wear.subtractClamped(8),
];
const reconcileRepairLine = [
  station.state.local.spareParts.subtractClamped(4),
  station.state.neighborhood.assemblyLines.add(1),
  station.state.local.wear.subtractClamped(8),
];
station.on("repairLine", repairLine).precondition(station.state.local.spareParts.atLeast(4), reconcileRepairLine);

const assembleMachine = [
  station.state.global.components.subtract(8),
  station.state.global.finishedMachines.add(1),
  station.state.local.wear.add(2),
];
const reconcileAssembleMachine = [
  station.state.global.components.subtractClamped(8),
  station.state.global.finishedMachines.add(1),
  station.state.local.wear.add(2),
];
station.on("assembleMachine", assembleMachine)
  .precondition(station.state.global.components.atLeast(8), reconcileAssembleMachine);

const exportMachine = [
  station.state.global.finishedMachines.subtract(1),
  station.state.neighborhood.dockSlots.subtractClamped(1),
  station.state.global.exportedMachines.add(1),
];
const reconcileExportMachine = [
  station.state.global.finishedMachines.subtractClamped(1),
  station.state.neighborhood.dockSlots.subtractClamped(1),
  station.state.global.exportedMachines.add(1),
];
station.on("exportMachine", exportMachine)
  .precondition(station.state.global.finishedMachines.atLeast(1), reconcileExportMachine);

const clearDocks = [
  station.state.neighborhood.dockSlots.add(5),
];
station.on("clearDocks", clearDocks).precondition(station.state.neighborhood.dockSlots.atLeast(0), clearDocks);

const acceptContract = [
  station.state.global.supplyContracts.add(1),
];
station.on("acceptContract", acceptContract).precondition(station.state.neighborhood.assemblyLines.atLeast(2), acceptContract);

const lineBreakdown = [
  station.state.neighborhood.assemblyLines.subtractClamped(1),
  station.state.local.scrap.add(6),
];
station.on("lineBreakdown", lineBreakdown).precondition(station.state.local.wear.atLeast(20), lineBreakdown);

station.on("recordProduction", station.state.global.productionRuns.add(1)).precondition(station.state.global.productionRuns.atLeast(0), station.state.global.productionRuns.add(1));
station.on("reportShipment", game.state.global.shipmentsDelivered.add(1));
station.on("readyRailDepot", station.state.global.railDepotReady.raise()).precondition(station.state.global.railDepotReady.atLeast(0), station.state.global.railDepotReady.raise());

player.on("commissionRail", game.state.global.railLinkOpen.raise());

export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player, station] });
