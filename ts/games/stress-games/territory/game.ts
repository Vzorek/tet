import {
  definePackage, DeviceClass, environment, event, global, local, neighborhood, object, random, sequence, setup,
} from "../../authoring.js";

const root = new DeviceClass("root", {
  info: object({
    season: global.number({ min: 0, max: 15 }, setup.fromBundle("season")),
  }),
  state: object({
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
  }),
}, { singleton: true });

const increaseDemand = sequence(
  root.state.marketDemand.add(8),
  root.state.tariff.add(2),
);
root.registerEvent("increaseDemand", root.state.marketDemand.atLeast(0), increaseDemand, increaseDemand);

const marketSlump = sequence(
  root.state.marketDemand.subtractClamped(15),
  root.state.tariff.subtractClamped(2),
);
root.registerEvent("marketSlump", root.state.marketDemand.atLeast(0), marketSlump, marketSlump);

const advanceProductionDay = sequence(
  root.state.productionDays.add(1),
  root.state.gridStorage.add(root.state.renewableOutput),
);
root.registerEvent("advanceProductionDay", root.state.productionDays.atLeast(0), advanceProductionDay, advanceProductionDay);

const cloudCover = sequence(
  root.state.renewableOutput.subtractClamped(15),
);
root.registerEvent("cloudCover", root.state.renewableOutput.atLeast(0), cloudCover, cloudCover);

const sunBreak = sequence(
  root.state.renewableOutput.add(20),
);
root.registerEvent("sunBreak", root.state.renewableOutput.atLeast(0), sunBreak, sunBreak);

const allocateGridPower = sequence(
  root.state.gridStorage.subtract(40),
  root.state.emergencyReserve.add(40),
);
const reconcileAllocateGridPower = sequence(
  root.state.gridStorage.subtractClamped(40),
  root.state.emergencyReserve.add(40),
);
root.registerEvent("allocateGridPower", root.state.gridStorage.atLeast(40), allocateGridPower, reconcileAllocateGridPower);

const mobilizePatrol = sequence(
  root.state.emergencyReserve.subtract(10),
  root.state.patrolCoverage.add(15),
);
const reconcileMobilizePatrol = sequence(
  root.state.emergencyReserve.subtractClamped(10),
  root.state.patrolCoverage.add(15),
);
root.registerEvent("mobilizePatrol", root.state.emergencyReserve.atLeast(10), mobilizePatrol, reconcileMobilizePatrol);

const floodRailYard = sequence(
  root.state.hazardLevel.add(25),
  root.state.roadsMaintained.subtractClamped(3),
);
root.registerEvent("floodRailYard", root.state.hazardLevel.atLeast(0), floodRailYard, floodRailYard);

const fundRoadRepair = sequence(
  root.state.infrastructureFunds.subtract(15),
  root.state.roadsMaintained.add(3),
);
const reconcileFundRoadRepair = sequence(
  root.state.infrastructureFunds.subtractClamped(15),
  root.state.roadsMaintained.add(3),
);
root.registerEvent("fundRoadRepair", root.state.infrastructureFunds.atLeast(15), fundRoadRepair, reconcileFundRoadRepair);

const collectTariffs = sequence(
  root.state.infrastructureFunds.add(root.state.tariff),
);
root.registerEvent("collectTariffs", root.state.tariff.atLeast(0), collectTariffs, collectTariffs);

const dispatchEmergencyPower = sequence(
  root.state.emergencyReserve.subtract(20),
  root.state.hazardLevel.subtractClamped(20),
);
const reconcileDispatchEmergencyPower = sequence(
  root.state.emergencyReserve.subtractClamped(20),
  root.state.hazardLevel.subtractClamped(20),
);
root.registerEvent("dispatchEmergencyPower", root.state.emergencyReserve.atLeast(20), dispatchEmergencyPower, reconcileDispatchEmergencyPower);

const conservePower = sequence(
  root.state.renewableOutput.add(10),
  root.state.patrolCoverage.subtractClamped(4),
);
root.registerEvent("conservePower", root.state.gridStorage.atLeast(0), conservePower, conservePower);

root.registerEvent("countShipment", root.state.shipmentsDelivered.add(1));
root.registerEvent("countSurvey", root.state.districtsSurveyed.add(1));
root.registerEvent("commissionRail", root.state.railLinkOpen.raise());

const player = new DeviceClass("player", {
  info: object({
    team: neighborhood.number({ min: 0, max: 7 }, setup.fromBundle("team")),
    miningYield: local.number({ min: 0, max: 10 }, setup.random.u32(4, 10)),
  }),
  state: object({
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
  }),
});

const mineOre = sequence(
  player.state.diesel.subtract(4),
  player.state.ore.add(player.info.miningYield),
  player.state.vehicleWear.add(3),
);
const reconcileMineOre = sequence(
  player.state.diesel.subtractClamped(4),
  player.state.ore.add(player.info.miningYield),
  player.state.vehicleWear.add(3),
);
player.registerEvent("mineOre", player.state.diesel.atLeast(4), mineOre, reconcileMineOre);

const quarryStone = sequence(
  player.state.diesel.subtract(3),
  player.state.stone.add(8),
  player.state.vehicleWear.add(2),
);
const reconcileQuarryStone = sequence(
  player.state.diesel.subtractClamped(3),
  player.state.stone.add(8),
  player.state.vehicleWear.add(2),
);
player.registerEvent("quarryStone", player.state.diesel.atLeast(3), quarryStone, reconcileQuarryStone);

const buyDiesel = sequence(
  player.state.contractCredits.subtract(5),
  player.state.diesel.add(15),
);
const reconcileBuyDiesel = sequence(
  player.state.contractCredits.subtractClamped(5),
  player.state.diesel.add(15),
);
player.registerEvent("buyDiesel", player.state.contractCredits.atLeast(5), buyDiesel, reconcileBuyDiesel);

const haulOre = sequence(
  player.state.ore.subtract(6),
  player.state.haulUnits.add(6),
  player.state.contractCredits.add(8),
);
const reconcileHaulOre = sequence(
  player.state.ore.subtractClamped(6),
  player.state.haulUnits.add(6),
  player.state.contractCredits.add(8),
);
player.registerEvent("haulOre", player.state.ore.atLeast(6), haulOre, reconcileHaulOre);

const reinforceDepot = sequence(
  player.state.stone.subtract(8),
  player.state.claimStrength.add(12),
  player.state.depotsServiced.add(1),
);
const reconcileReinforceDepot = sequence(
  player.state.stone.subtractClamped(8),
  player.state.claimStrength.add(12),
  player.state.depotsServiced.add(1),
);
player.registerEvent("reinforceDepot", player.state.stone.atLeast(8), reinforceDepot, reconcileReinforceDepot);

const repairVehicle = sequence(
  player.state.repairKits.subtract(1),
  player.state.vehicleWear.subtractClamped(30),
);
const reconcileRepairVehicle = sequence(
  player.state.repairKits.subtractClamped(1),
  player.state.vehicleWear.subtractClamped(30),
);
player.registerEvent("repairVehicle", player.state.repairKits.atLeast(1), repairVehicle, reconcileRepairVehicle);

const orderParts = sequence(
  player.state.contractCredits.subtract(8),
  player.state.machineParts.add(4),
);
const reconcileOrderParts = sequence(
  player.state.contractCredits.subtractClamped(8),
  player.state.machineParts.add(4),
);
player.registerEvent("orderParts", player.state.contractCredits.atLeast(8), orderParts, reconcileOrderParts);

const assembleRepairKit = sequence(
  player.state.machineParts.subtract(2),
  player.state.repairKits.add(1),
);
const reconcileAssembleRepairKit = sequence(
  player.state.machineParts.subtractClamped(2),
  player.state.repairKits.add(1),
);
player.registerEvent("assembleRepairKit", player.state.machineParts.atLeast(2), assembleRepairKit, reconcileAssembleRepairKit);

const deploySurveyMarkers = sequence(
  player.state.surveySupplies.subtract(2),
  player.state.surveyMarkers.add(3),
);
const reconcileDeploySurveyMarkers = sequence(
  player.state.surveySupplies.subtractClamped(2),
  player.state.surveyMarkers.add(3),
);
player.registerEvent("deploySurveyMarkers", player.state.surveySupplies.atLeast(2), deploySurveyMarkers, reconcileDeploySurveyMarkers);

const registerClaim = sequence(
  player.state.surveyMarkers.subtract(3),
  player.state.claimStrength.add(15),
);
const reconcileRegisterClaim = sequence(
  player.state.surveyMarkers.subtractClamped(3),
  player.state.claimStrength.add(15),
);
player.registerEvent("registerClaim", player.state.surveyMarkers.atLeast(3), registerClaim, reconcileRegisterClaim);

const patrolClaim = sequence(
  player.state.diesel.subtract(2),
  player.state.patrolHours.add(2),
);
const reconcilePatrolClaim = sequence(
  player.state.diesel.subtractClamped(2),
  player.state.patrolHours.add(2),
);
player.registerEvent("patrolClaim", player.state.diesel.atLeast(2), patrolClaim, reconcilePatrolClaim);

const raidLoss = sequence(
  player.state.claimStrength.subtractClamped(20),
  player.state.surveySupplies.subtractClamped(2),
);
player.registerEvent("raidLoss", player.state.claimStrength.atLeast(0), raidLoss, raidLoss);

player.registerEvent("fileSurvey", player.state.surveysFiled.add(1));
player.registerEvent("reportDistrict", root.state.districtsSurveyed.add(1));
player.registerEvent("establishBase", player.state.baseEstablished.raise());

const station = new DeviceClass("station", {
  info: object({
    district: neighborhood.number({ min: 0, max: 15 }, setup.fromBundle("district")),
    salvageYield: local.number({ min: 0, max: 5 }, setup.random.u32(2, 5)),
  }),
  state: object({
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
  }),
});

const recipe = event.capture({
  recipeOre: event.u32(1, 16),
  shipment: event.list(2, event.u32(0, 10)),
  bonus: random.u32(1, 3),
});
const fabricatedComponents = sequence(
  station.state.components.add(recipe.shipment.at(0)),
  station.state.components.add(recipe.shipment.at(1)),
  station.state.components.add(recipe.bonus),
);
station.registerEvent(
  "fabricate", recipe, station.state.ore.atLeast(recipe.recipeOre),
  sequence(station.state.ore.subtract(recipe.recipeOre), fabricatedComponents),
  sequence(station.state.ore.subtractClamped(recipe.recipeOre), fabricatedComponents),
);

const seizeOre = sequence(
  station.state.ore.set(0),
);
station.registerEvent("seizeOre", station.state.ore.atLeast(0), seizeOre, seizeOre);

const receiveOre = sequence(
  station.state.ore.add(10),
);
station.registerEvent("receiveOre", station.state.ore.atLeast(0), receiveOre, receiveOre);

const receiveCoolant = sequence(
  station.state.coolant.add(8),
);
station.registerEvent("receiveCoolant", station.state.coolant.atLeast(0), receiveCoolant, receiveCoolant);

const coolMachinery = sequence(
  station.state.coolant.subtract(3),
  station.state.wear.subtractClamped(12),
);
const reconcileCoolMachinery = sequence(
  station.state.coolant.subtractClamped(3),
  station.state.wear.subtractClamped(12),
);
station.registerEvent("coolMachinery", station.state.coolant.atLeast(3), coolMachinery, reconcileCoolMachinery);

const restoreEnergy = sequence(
  station.state.energy.add(20),
);
station.registerEvent("restoreEnergy", station.state.energy.atLeast(0), restoreEnergy, restoreEnergy);

const machineParts = sequence(
  station.state.energy.subtract(10),
  station.state.scrap.subtractClamped(3),
  station.state.spareParts.add(station.info.salvageYield),
);
const reconcileMachineParts = sequence(
  station.state.energy.subtractClamped(10),
  station.state.scrap.subtractClamped(3),
  station.state.spareParts.add(station.info.salvageYield),
);
station.registerEvent("machineParts", station.state.energy.atLeast(10), machineParts, reconcileMachineParts);

const repairLine = sequence(
  station.state.spareParts.subtract(4),
  station.state.assemblyLines.add(1),
  station.state.wear.subtractClamped(8),
);
const reconcileRepairLine = sequence(
  station.state.spareParts.subtractClamped(4),
  station.state.assemblyLines.add(1),
  station.state.wear.subtractClamped(8),
);
station.registerEvent("repairLine", station.state.spareParts.atLeast(4), repairLine, reconcileRepairLine);

const assembleMachine = sequence(
  station.state.components.subtract(8),
  station.state.finishedMachines.add(1),
  station.state.wear.add(2),
);
const reconcileAssembleMachine = sequence(
  station.state.components.subtractClamped(8),
  station.state.finishedMachines.add(1),
  station.state.wear.add(2),
);
station.registerEvent("assembleMachine", station.state.components.atLeast(8), assembleMachine, reconcileAssembleMachine);

const exportMachine = sequence(
  station.state.finishedMachines.subtract(1),
  station.state.dockSlots.subtractClamped(1),
  station.state.exportedMachines.add(1),
);
const reconcileExportMachine = sequence(
  station.state.finishedMachines.subtractClamped(1),
  station.state.dockSlots.subtractClamped(1),
  station.state.exportedMachines.add(1),
);
station.registerEvent("exportMachine", station.state.finishedMachines.atLeast(1), exportMachine, reconcileExportMachine);

const clearDocks = sequence(
  station.state.dockSlots.add(5),
);
station.registerEvent("clearDocks", station.state.dockSlots.atLeast(0), clearDocks, clearDocks);

const acceptContract = sequence(
  station.state.supplyContracts.add(1),
);
station.registerEvent("acceptContract", station.state.assemblyLines.atLeast(2), acceptContract, acceptContract);

const lineBreakdown = sequence(
  station.state.assemblyLines.subtractClamped(1),
  station.state.scrap.add(6),
);
station.registerEvent("lineBreakdown", station.state.wear.atLeast(20), lineBreakdown, lineBreakdown);

station.registerEvent("recordProduction", station.state.productionRuns.add(1));
station.registerEvent("reportShipment", root.state.shipmentsDelivered.add(1));
station.registerEvent("readyRailDepot", station.state.railDepotReady.raise());

export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player, station] });
