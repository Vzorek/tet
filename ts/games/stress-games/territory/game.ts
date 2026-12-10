import {
  definePackage, deviceClass, environment, event, global, local, neighborhood, random, setup,
} from "../../authoring.js";

const root = deviceClass({
  name: "root", singleton: true,
  params: {
    season: setup.number({ min: 0, max: 15 }),
  },
  state: {
    marketDemand: global.number({ min: 0, max: 100 }, 50),
    tariff: global.number({ min: 0, max: 100 }, 10),
    renewableOutput: global.number({ min: 0, max: 100 }, 50),
    gridStorage: global.number({ min: 0, max: 1000 }, 100),
    emergencyReserve: global.number({ min: 0, max: 1000 }, 70),
    patrolCoverage: neighborhood.number({ min: 0, max: 100 }, 20),
    infrastructureFunds: local.number({ min: 0, max: 1000 }, 60),
    roadsMaintained: global.number({ min: 0, max: 100 }, 0),
    productionDays: global.number({ min: 0, max: 1000 }, 0),
    hazardLevel: global.number({ min: 0, max: 100 }, 0),
    shipmentsDelivered: environment.GCounter(),
    districtsSurveyed: environment.GCounter(),
    railLinkOpen: environment.Flag(),
  },
});

const increaseDemand = [
  root.state.marketDemand.add(8),
  root.state.tariff.add(2),
];
root.on("increaseDemand", increaseDemand).precondition(root.state.marketDemand.atLeast(0), increaseDemand);

const marketSlump = [
  root.state.marketDemand.subtractClamped(15),
  root.state.tariff.subtractClamped(2),
];
root.on("marketSlump", marketSlump).precondition(root.state.marketDemand.atLeast(0), marketSlump);

const advanceProductionDay = [
  root.state.productionDays.add(1),
  root.state.gridStorage.add(root.state.renewableOutput),
];
root.on("advanceProductionDay", advanceProductionDay)
  .precondition(root.state.productionDays.atLeast(0), advanceProductionDay);

const cloudCover = [
  root.state.renewableOutput.subtractClamped(15),
];
root.on("cloudCover", cloudCover).precondition(root.state.renewableOutput.atLeast(0), cloudCover);

const sunBreak = [
  root.state.renewableOutput.add(20),
];
root.on("sunBreak", sunBreak).precondition(root.state.renewableOutput.atLeast(0), sunBreak);

const allocateGridPower = [
  root.state.gridStorage.subtract(40),
  root.state.emergencyReserve.add(40),
];
const reconcileAllocateGridPower = [
  root.state.gridStorage.subtractClamped(40),
  root.state.emergencyReserve.add(40),
];
root.on("allocateGridPower", allocateGridPower)
  .precondition(root.state.gridStorage.atLeast(40), reconcileAllocateGridPower);

const mobilizePatrol = [
  root.state.emergencyReserve.subtract(10),
  root.state.patrolCoverage.add(15),
];
const reconcileMobilizePatrol = [
  root.state.emergencyReserve.subtractClamped(10),
  root.state.patrolCoverage.add(15),
];
root.on("mobilizePatrol", mobilizePatrol)
  .precondition(root.state.emergencyReserve.atLeast(10), reconcileMobilizePatrol);

const floodRailYard = [
  root.state.hazardLevel.add(25),
  root.state.roadsMaintained.subtractClamped(3),
];
root.on("floodRailYard", floodRailYard).precondition(root.state.hazardLevel.atLeast(0), floodRailYard);

const fundRoadRepair = [
  root.state.infrastructureFunds.subtract(15),
  root.state.roadsMaintained.add(3),
];
const reconcileFundRoadRepair = [
  root.state.infrastructureFunds.subtractClamped(15),
  root.state.roadsMaintained.add(3),
];
root.on("fundRoadRepair", fundRoadRepair)
  .precondition(root.state.infrastructureFunds.atLeast(15), reconcileFundRoadRepair);

const collectTariffs = [
  root.state.infrastructureFunds.add(root.state.tariff),
];
root.on("collectTariffs", collectTariffs).precondition(root.state.tariff.atLeast(0), collectTariffs);

const dispatchEmergencyPower = [
  root.state.emergencyReserve.subtract(20),
  root.state.hazardLevel.subtractClamped(20),
];
const reconcileDispatchEmergencyPower = [
  root.state.emergencyReserve.subtractClamped(20),
  root.state.hazardLevel.subtractClamped(20),
];
root.on("dispatchEmergencyPower", dispatchEmergencyPower)
  .precondition(root.state.emergencyReserve.atLeast(20), reconcileDispatchEmergencyPower);

const conservePower = [
  root.state.renewableOutput.add(10),
  root.state.patrolCoverage.subtractClamped(4),
];
root.on("conservePower", conservePower).precondition(root.state.gridStorage.atLeast(0), conservePower);

root.on("countShipment", root.state.shipmentsDelivered.add(1));
root.on("countSurvey", root.state.districtsSurveyed.add(1));
root.on("commissionRail", root.state.railLinkOpen.raise());

const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 7 }),
    miningYield: setup.random.u32(4, 10),
  },
  state: {
    ore: local.number({ min: 0, max: 1000 }, 8),
    stone: local.number({ min: 0, max: 1000 }, 0),
    diesel: local.number({ min: 0, max: 100 }, 20),
    repairKits: local.number({ min: 0, max: 100 }, 3),
    machineParts: local.number({ min: 0, max: 100 }, 0),
    vehicleWear: local.number({ min: 0, max: 100 }, 0),
    surveySupplies: local.number({ min: 0, max: 100 }, 10),
    surveyMarkers: neighborhood.number({ min: 0, max: 100 }, 0),
    claimStrength: neighborhood.number({ min: 0, max: 100 }, 0),
    patrolHours: neighborhood.number({ min: 0, max: 100 }, 0),
    contractCredits: global.number({ min: 0, max: 1000 }, 0),
    haulUnits: global.number({ min: 0, max: 1000 }, 0),
    depotsServiced: global.number({ min: 0, max: 1000 }, 0),
    surveysFiled: global.GCounter(),
    baseEstablished: neighborhood.Flag(),
  },
});

const mineOre = [
  player.state.diesel.subtract(4),
  player.state.ore.add(player.params.miningYield),
  player.state.vehicleWear.add(3),
];
const reconcileMineOre = [
  player.state.diesel.subtractClamped(4),
  player.state.ore.add(player.params.miningYield),
  player.state.vehicleWear.add(3),
];
player.on("mineOre", mineOre).precondition(player.state.diesel.atLeast(4), reconcileMineOre);

const quarryStone = [
  player.state.diesel.subtract(3),
  player.state.stone.add(8),
  player.state.vehicleWear.add(2),
];
const reconcileQuarryStone = [
  player.state.diesel.subtractClamped(3),
  player.state.stone.add(8),
  player.state.vehicleWear.add(2),
];
player.on("quarryStone", quarryStone).precondition(player.state.diesel.atLeast(3), reconcileQuarryStone);

const buyDiesel = [
  player.state.contractCredits.subtract(5),
  player.state.diesel.add(15),
];
const reconcileBuyDiesel = [
  player.state.contractCredits.subtractClamped(5),
  player.state.diesel.add(15),
];
player.on("buyDiesel", buyDiesel).precondition(player.state.contractCredits.atLeast(5), reconcileBuyDiesel);

const haulOre = [
  player.state.ore.subtract(6),
  player.state.haulUnits.add(6),
  player.state.contractCredits.add(8),
];
const reconcileHaulOre = [
  player.state.ore.subtractClamped(6),
  player.state.haulUnits.add(6),
  player.state.contractCredits.add(8),
];
player.on("haulOre", haulOre).precondition(player.state.ore.atLeast(6), reconcileHaulOre);

const reinforceDepot = [
  player.state.stone.subtract(8),
  player.state.claimStrength.add(12),
  player.state.depotsServiced.add(1),
];
const reconcileReinforceDepot = [
  player.state.stone.subtractClamped(8),
  player.state.claimStrength.add(12),
  player.state.depotsServiced.add(1),
];
player.on("reinforceDepot", reinforceDepot).precondition(player.state.stone.atLeast(8), reconcileReinforceDepot);

const repairVehicle = [
  player.state.repairKits.subtract(1),
  player.state.vehicleWear.subtractClamped(30),
];
const reconcileRepairVehicle = [
  player.state.repairKits.subtractClamped(1),
  player.state.vehicleWear.subtractClamped(30),
];
player.on("repairVehicle", repairVehicle).precondition(player.state.repairKits.atLeast(1), reconcileRepairVehicle);

const orderParts = [
  player.state.contractCredits.subtract(8),
  player.state.machineParts.add(4),
];
const reconcileOrderParts = [
  player.state.contractCredits.subtractClamped(8),
  player.state.machineParts.add(4),
];
player.on("orderParts", orderParts).precondition(player.state.contractCredits.atLeast(8), reconcileOrderParts);

const assembleRepairKit = [
  player.state.machineParts.subtract(2),
  player.state.repairKits.add(1),
];
const reconcileAssembleRepairKit = [
  player.state.machineParts.subtractClamped(2),
  player.state.repairKits.add(1),
];
player.on("assembleRepairKit", assembleRepairKit)
  .precondition(player.state.machineParts.atLeast(2), reconcileAssembleRepairKit);

const deploySurveyMarkers = [
  player.state.surveySupplies.subtract(2),
  player.state.surveyMarkers.add(3),
];
const reconcileDeploySurveyMarkers = [
  player.state.surveySupplies.subtractClamped(2),
  player.state.surveyMarkers.add(3),
];
player.on("deploySurveyMarkers", deploySurveyMarkers)
  .precondition(player.state.surveySupplies.atLeast(2), reconcileDeploySurveyMarkers);

const registerClaim = [
  player.state.surveyMarkers.subtract(3),
  player.state.claimStrength.add(15),
];
const reconcileRegisterClaim = [
  player.state.surveyMarkers.subtractClamped(3),
  player.state.claimStrength.add(15),
];
player.on("registerClaim", registerClaim).precondition(player.state.surveyMarkers.atLeast(3), reconcileRegisterClaim);

const patrolClaim = [
  player.state.diesel.subtract(2),
  player.state.patrolHours.add(2),
];
const reconcilePatrolClaim = [
  player.state.diesel.subtractClamped(2),
  player.state.patrolHours.add(2),
];
player.on("patrolClaim", patrolClaim).precondition(player.state.diesel.atLeast(2), reconcilePatrolClaim);

const raidLoss = [
  player.state.claimStrength.subtractClamped(20),
  player.state.surveySupplies.subtractClamped(2),
];
player.on("raidLoss", raidLoss).precondition(player.state.claimStrength.atLeast(0), raidLoss);

player.on("fileSurvey", player.state.surveysFiled.add(1));
player.on("reportDistrict", root.state.districtsSurveyed.add(1));
player.on("establishBase", player.state.baseEstablished.raise());

const station = deviceClass({
  name: "station",
  params: {
    district: setup.number({ min: 0, max: 15 }),
    salvageYield: setup.random.u32(2, 5),
  },
  state: {
    ore: local.number(16),
    components: global.number(),
    energy: local.number({ min: 0, max: 100 }, 80),
    coolant: local.number({ min: 0, max: 100 }, 12),
    assemblyLines: neighborhood.number({ min: 0, max: 50 }, 2),
    finishedMachines: global.number({ min: 0, max: 1000 }, 0),
    scrap: local.number({ min: 0, max: 1000 }, 10),
    spareParts: local.number({ min: 0, max: 100 }, 4),
    wear: local.number({ min: 0, max: 100 }, 0),
    dockSlots: neighborhood.number({ min: 0, max: 100 }, 6),
    exportedMachines: global.number({ min: 0, max: 1000 }, 0),
    supplyContracts: global.number({ min: 0, max: 1000 }, 0),
    productionRuns: global.GCounter(),
    railDepotReady: global.Flag(),
  },
});

const recipe = station.input("fabricate", {
  recipeOre: event.u32(1, 16),
  shipment: event.list(2, event.u32(0, 10)),
  bonus: random.u32(1, 3),
});
const fabricatedComponents = [
  station.state.components.add(recipe.shipment.at(0)),
  station.state.components.add(recipe.shipment.at(1)),
  station.state.components.add(recipe.bonus),
];
station.on(recipe, [station.state.ore.subtract(recipe.recipeOre), fabricatedComponents])
  .precondition(station.state.ore.atLeast(recipe.recipeOre), [station.state.ore.subtractClamped(recipe.recipeOre), fabricatedComponents]);

const seizeOre = [
  station.state.ore.set(0),
];
station.on("seizeOre", seizeOre).precondition(station.state.ore.atLeast(0), seizeOre);

const receiveOre = [
  station.state.ore.add(10),
];
station.on("receiveOre", receiveOre).precondition(station.state.ore.atLeast(0), receiveOre);

const receiveCoolant = [
  station.state.coolant.add(8),
];
station.on("receiveCoolant", receiveCoolant).precondition(station.state.coolant.atLeast(0), receiveCoolant);

const coolMachinery = [
  station.state.coolant.subtract(3),
  station.state.wear.subtractClamped(12),
];
const reconcileCoolMachinery = [
  station.state.coolant.subtractClamped(3),
  station.state.wear.subtractClamped(12),
];
station.on("coolMachinery", coolMachinery).precondition(station.state.coolant.atLeast(3), reconcileCoolMachinery);

const restoreEnergy = [
  station.state.energy.add(20),
];
station.on("restoreEnergy", restoreEnergy).precondition(station.state.energy.atLeast(0), restoreEnergy);

const machineParts = [
  station.state.energy.subtract(10),
  station.state.scrap.subtractClamped(3),
  station.state.spareParts.add(station.params.salvageYield),
];
const reconcileMachineParts = [
  station.state.energy.subtractClamped(10),
  station.state.scrap.subtractClamped(3),
  station.state.spareParts.add(station.params.salvageYield),
];
station.on("machineParts", machineParts).precondition(station.state.energy.atLeast(10), reconcileMachineParts);

const repairLine = [
  station.state.spareParts.subtract(4),
  station.state.assemblyLines.add(1),
  station.state.wear.subtractClamped(8),
];
const reconcileRepairLine = [
  station.state.spareParts.subtractClamped(4),
  station.state.assemblyLines.add(1),
  station.state.wear.subtractClamped(8),
];
station.on("repairLine", repairLine).precondition(station.state.spareParts.atLeast(4), reconcileRepairLine);

const assembleMachine = [
  station.state.components.subtract(8),
  station.state.finishedMachines.add(1),
  station.state.wear.add(2),
];
const reconcileAssembleMachine = [
  station.state.components.subtractClamped(8),
  station.state.finishedMachines.add(1),
  station.state.wear.add(2),
];
station.on("assembleMachine", assembleMachine)
  .precondition(station.state.components.atLeast(8), reconcileAssembleMachine);

const exportMachine = [
  station.state.finishedMachines.subtract(1),
  station.state.dockSlots.subtractClamped(1),
  station.state.exportedMachines.add(1),
];
const reconcileExportMachine = [
  station.state.finishedMachines.subtractClamped(1),
  station.state.dockSlots.subtractClamped(1),
  station.state.exportedMachines.add(1),
];
station.on("exportMachine", exportMachine)
  .precondition(station.state.finishedMachines.atLeast(1), reconcileExportMachine);

const clearDocks = [
  station.state.dockSlots.add(5),
];
station.on("clearDocks", clearDocks).precondition(station.state.dockSlots.atLeast(0), clearDocks);

const acceptContract = [
  station.state.supplyContracts.add(1),
];
station.on("acceptContract", acceptContract).precondition(station.state.assemblyLines.atLeast(2), acceptContract);

const lineBreakdown = [
  station.state.assemblyLines.subtractClamped(1),
  station.state.scrap.add(6),
];
station.on("lineBreakdown", lineBreakdown).precondition(station.state.wear.atLeast(20), lineBreakdown);

station.on("recordProduction", station.state.productionRuns.add(1));
station.on("reportShipment", root.state.shipmentsDelivered.add(1));
station.on("readyRailDepot", station.state.railDepotReady.raise());

export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player, station] });
