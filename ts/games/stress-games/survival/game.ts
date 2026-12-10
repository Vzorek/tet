import {
  definePackage, deviceClass, literal, environment, event, global, local, neighborhood, random, setup,
} from "../../authoring.js";

const root = deviceClass({
  name: "root", singleton: true,
  params: {
    season: setup.number({ min: 0, max: 15 }),
  },
  state: {
    stormLevel: global.number({ min: 0, max: 100 }, 0),
    airQuality: global.number({ min: 0, max: 100 }, 100),
    daysElapsed: global.number({ min: 0, max: 1000 }, 0),
    reliefStock: global.number({ min: 0, max: 400 }, 60),
    gridPower: global.number({ min: 0, max: 100 }, 80),
    floodDepth: global.number({ min: 0, max: 100 }, 0),
    smokeDensity: global.number({ min: 0, max: 100 }, 0),
    radioRadius: neighborhood.number({ min: 0, max: 100 }, 60),
    repairBudget: local.number({ min: 0, max: 400 }, 40),
    routesMapped: environment.GCounter(),
    sheltersCertified: environment.GCounter(),
    evacuationOpen: environment.Flag(),
  },
});

const advanceDay = [
  root.state.daysElapsed.add(1),
  root.state.airQuality.subtractClamped(2),
];
root.on("advanceDay", advanceDay).precondition(root.state.daysElapsed.atLeast(0), advanceDay);

const stormWarning = [
  root.state.stormLevel.add(25),
  root.state.radioRadius.subtractClamped(15),
  root.state.airQuality.subtractClamped(10),
];
root.on("stormWarning", stormWarning).precondition(root.state.stormLevel.atLeast(0), stormWarning);

const stormPasses = [
  root.state.stormLevel.subtractClamped(25),
  root.state.smokeDensity.subtractClamped(12),
  root.state.airQuality.add(10),
];
root.on("stormPasses", stormPasses).precondition(root.state.stormLevel.atLeast(0), stormPasses);

const flashFlood = [
  root.state.floodDepth.add(20),
  root.state.gridPower.subtractClamped(10),
];
const reconcileFlashFlood = [
  root.state.floodDepth.add(20),
  root.state.gridPower.subtractClamped(10),
];
root.on("flashFlood", flashFlood).precondition(root.state.stormLevel.atLeast(10), reconcileFlashFlood);

const drainFloodwater = [
  root.state.floodDepth.subtract(10),
  root.state.airQuality.add(5),
];
const reconcileDrainFloodwater = [
  root.state.floodDepth.subtractClamped(10),
  root.state.airQuality.add(5),
];
root.on("drainFloodwater", drainFloodwater).precondition(root.state.floodDepth.atLeast(10), reconcileDrainFloodwater);

const receiveRelief = [
  root.state.reliefStock.add(20),
];
root.on("receiveRelief", receiveRelief).precondition(root.state.daysElapsed.atLeast(0), receiveRelief);

const releaseRelief = [
  root.state.reliefStock.subtract(15),
];
const reconcileReleaseRelief = [
  root.state.reliefStock.subtractClamped(15),
];
root.on("releaseRelief", releaseRelief).precondition(root.state.reliefStock.atLeast(15), reconcileReleaseRelief);

const restoreGrid = [
  root.state.repairBudget.subtract(10),
  root.state.gridPower.add(20),
];
const reconcileRestoreGrid = [
  root.state.repairBudget.subtractClamped(10),
  root.state.gridPower.add(20),
];
root.on("restoreGrid", restoreGrid).precondition(root.state.repairBudget.atLeast(10), reconcileRestoreGrid);

const gridFailure = [
  root.state.gridPower.subtractClamped(30),
  root.state.radioRadius.subtractClamped(10),
];
root.on("gridFailure", gridFailure).precondition(root.state.gridPower.atLeast(0), gridFailure);

const collectRepairGrant = [
  root.state.repairBudget.add(15),
];
root.on("collectRepairGrant", collectRepairGrant).precondition(root.state.repairBudget.atLeast(0), collectRepairGrant);

const boostRadio = [
  root.state.gridPower.subtract(10),
  root.state.radioRadius.add(15),
];
const reconcileBoostRadio = [
  root.state.gridPower.subtractClamped(10),
  root.state.radioRadius.add(15),
];
root.on("boostRadio", boostRadio).precondition(root.state.gridPower.atLeast(10), reconcileBoostRadio);

const airborneDust = [
  root.state.smokeDensity.add(20),
  root.state.airQuality.subtractClamped(15),
];
root.on("airborneDust", airborneDust).precondition(root.state.airQuality.atLeast(0), airborneDust);

root.on("recordRoute", root.state.routesMapped.add(1));
root.on("certifyShelter", root.state.sheltersCertified.add(1));
root.on("openEvacuation", root.state.evacuationOpen.raise());

const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 7 }),
    carrySkill: setup.random.u32(3, 8),
    healthLimit: literal.number(100),
  },
  state: {
    fuel: local.number({ min: 0, max: 100 }, 10),
    health: local.number({ min: 0, max: 100 }, 100),
    hydration: local.number({ min: 0, max: 100 }, 75),
    ore: local.number(),
    food: local.number(10),
    scrap: local.number(),
    tools: local.number({ min: 0, max: 100 }, 0),
    medicine: local.number({ min: 0, max: 100 }, 0),
    water: local.number({ min: 0, max: 100 }, 12),
    parts: local.number({ min: 0, max: 100 }, 5),
    sectorsSurveyed: neighborhood.number(),
    campSupplies: neighborhood.number(),
    radioCharge: neighborhood.number({ min: 0, max: 100 }, 20),
    rescues: global.number({ min: 0, max: 1000 }, 0),
    fieldNotes: global.GCounter(),
    shelterReady: neighborhood.Flag(),
  },
});

const exploration = player.input("explore", {
  fuelCost: event.u32(1, 8),
  routeSupplies: event.list(2, event.u32(0, 10)),
  finds: random.list(3, random.u32(2, 6)),
});

const explorationFinds = [
  player.state.ore.add(exploration.finds.at(0)),
  player.state.food.add(exploration.finds.at(1)),
  player.state.scrap.add(exploration.finds.at(2)),
  player.state.campSupplies.add(exploration.routeSupplies.at(0)),
  player.state.campSupplies.add(exploration.routeSupplies.at(1)),
  player.state.sectorsSurveyed.add(1),
];
player.on(exploration, [player.state.fuel.subtract(exploration.fuelCost), explorationFinds])
  .precondition(player.state.fuel.atLeast(exploration.fuelCost), [player.state.fuel.subtractClamped(exploration.fuelCost), explorationFinds]);

const drainFuel = [
  player.state.fuel.subtractClamped(100),
];
player.on("drainFuel", drainFuel).precondition(player.state.fuel.atLeast(0), drainFuel);

const refuel = [
  player.state.fuel.add(10),
];
player.on("refuel", refuel).precondition(player.state.fuel.atLeast(0), refuel);

const eatRation = [
  player.state.food.subtract(2),
  player.state.health.add(6),
];
const reconcileEatRation = [
  player.state.food.subtractClamped(2),
  player.state.health.add(6),
];
player.on("eatRation", eatRation).precondition(player.state.food.atLeast(2), reconcileEatRation);

const drinkWater = [
  player.state.water.subtract(3),
  player.state.hydration.add(15),
];
const reconcileDrinkWater = [
  player.state.water.subtractClamped(3),
  player.state.hydration.add(15),
];
player.on("drinkWater", drinkWater).precondition(player.state.water.atLeast(3), reconcileDrinkWater);

const fillBottle = [
  player.state.water.add(8),
];
player.on("fillBottle", fillBottle).precondition(player.state.water.atLeast(0), fillBottle);

const heatExposure = [
  player.state.health.subtractClamped(12),
  player.state.hydration.subtractClamped(18),
];
player.on("heatExposure", heatExposure).precondition(player.state.health.atLeast(0), heatExposure);

const treatWound = [
  player.state.medicine.subtract(1),
  player.state.health.add(20),
];
const reconcileTreatWound = [
  player.state.medicine.subtractClamped(1),
  player.state.health.add(20),
];
player.on("treatWound", treatWound).precondition(player.state.medicine.atLeast(1), reconcileTreatWound);

const assembleTool = [
  player.state.scrap.subtract(5),
  player.state.tools.add(1),
];
const reconcileAssembleTool = [
  player.state.scrap.subtractClamped(5),
  player.state.tools.add(1),
];
player.on("assembleTool", assembleTool).precondition(player.state.scrap.atLeast(5), reconcileAssembleTool);

const salvageParts = [
  player.state.tools.subtract(1),
  player.state.parts.add(player.params.carrySkill),
];
const reconcileSalvageParts = [
  player.state.tools.subtractClamped(1),
  player.state.parts.add(player.params.carrySkill),
];
player.on("salvageParts", salvageParts).precondition(player.state.tools.atLeast(1), reconcileSalvageParts);

const repairRadio = [
  player.state.parts.subtract(3),
  player.state.radioCharge.add(20),
];
const reconcileRepairRadio = [
  player.state.parts.subtractClamped(3),
  player.state.radioCharge.add(20),
];
player.on("repairRadio", repairRadio).precondition(player.state.parts.atLeast(3), reconcileRepairRadio);

const transmitRescue = [
  player.state.radioCharge.subtract(8),
  player.state.rescues.add(1),
];
const reconcileTransmitRescue = [
  player.state.radioCharge.subtractClamped(8),
  player.state.rescues.add(1),
];
player.on("transmitRescue", transmitRescue).precondition(player.state.radioCharge.atLeast(8), reconcileTransmitRescue);

const cacheFood = [
  player.state.food.subtract(4),
  player.state.campSupplies.add(4),
];
const reconcileCacheFood = [
  player.state.food.subtractClamped(4),
  player.state.campSupplies.add(4),
];
player.on("cacheFood", cacheFood).precondition(player.state.food.atLeast(4), reconcileCacheFood);

const tradeOre = [
  player.state.ore.subtract(6),
  player.state.medicine.add(2),
];
const reconcileTradeOre = [
  player.state.ore.subtractClamped(6),
  player.state.medicine.add(2),
];
player.on("tradeOre", tradeOre).precondition(player.state.ore.atLeast(6), reconcileTradeOre);

const shelterRest = [
  player.state.campSupplies.subtract(2),
  player.state.health.add(12),
];
const reconcileShelterRest = [
  player.state.campSupplies.subtractClamped(2),
  player.state.health.add(12),
];
player.on("shelterRest", shelterRest).precondition(player.state.campSupplies.atLeast(2), reconcileShelterRest);

player.on("publishNotes", player.state.fieldNotes.add(1));
player.on("reportMappedRoute", root.state.routesMapped.add(1));
player.on("markShelterReady", player.state.shelterReady.raise());

const station = deviceClass({
  name: "station",
  params: {
    district: setup.number({ min: 0, max: 15 }),
    filterEfficiency: setup.random.u32(5, 10),
  },
  state: {
    rawWater: local.number({ min: 0, max: 1000 }, 40),
    cleanWater: neighborhood.number({ min: 0, max: 1000 }, 20),
    power: local.number({ min: 0, max: 100 }, 55),
    filters: local.number({ min: 0, max: 100 }, 12),
    medicalStock: neighborhood.number({ min: 0, max: 100 }, 12),
    bedSpaces: neighborhood.number({ min: 0, max: 100 }, 8),
    rations: neighborhood.number({ min: 0, max: 1000 }, 10),
    scrap: local.number({ min: 0, max: 1000 }, 20),
    parts: local.number({ min: 0, max: 100 }, 12),
    integrity: global.number({ min: 0, max: 100 }, 100),
    patientsTreated: global.number({ min: 0, max: 1000 }, 0),
    supplyCrates: global.number({ min: 0, max: 1000 }, 0),
    inspections: global.GCounter(),
    beaconInstalled: neighborhood.Flag(),
  },
});

const collectRain = [
  station.state.rawWater.add(14),
];
station.on("collectRain", collectRain).precondition(station.state.rawWater.atLeast(0), collectRain);

const purifyWater = [
  station.state.filters.subtract(1),
  station.state.rawWater.subtractClamped(8),
  station.state.cleanWater.add(station.params.filterEfficiency),
];
const reconcilePurifyWater = [
  station.state.filters.subtractClamped(1),
  station.state.rawWater.subtractClamped(8),
  station.state.cleanWater.add(station.params.filterEfficiency),
];
station.on("purifyWater", purifyWater).precondition(station.state.filters.atLeast(1), reconcilePurifyWater);

const deliverWater = [
  station.state.cleanWater.subtract(8),
  station.state.supplyCrates.add(1),
];
const reconcileDeliverWater = [
  station.state.cleanWater.subtractClamped(8),
  station.state.supplyCrates.add(1),
];
station.on("deliverWater", deliverWater).precondition(station.state.cleanWater.atLeast(8), reconcileDeliverWater);

const installFilters = [
  station.state.scrap.subtract(10),
  station.state.filters.add(4),
];
const reconcileInstallFilters = [
  station.state.scrap.subtractClamped(10),
  station.state.filters.add(4),
];
station.on("installFilters", installFilters).precondition(station.state.scrap.atLeast(10), reconcileInstallFilters);

const chargeStorage = [
  station.state.power.add(20),
];
station.on("chargeStorage", chargeStorage).precondition(station.state.power.atLeast(0), chargeStorage);

const refrigerateMedicine = [
  station.state.power.subtract(5),
  station.state.medicalStock.add(4),
];
const reconcileRefrigerateMedicine = [
  station.state.power.subtractClamped(5),
  station.state.medicalStock.add(4),
];
station.on("refrigerateMedicine", refrigerateMedicine)
  .precondition(station.state.power.atLeast(5), reconcileRefrigerateMedicine);

const treatPatient = [
  station.state.medicalStock.subtract(2),
  station.state.patientsTreated.add(1),
];
const reconcileTreatPatient = [
  station.state.medicalStock.subtractClamped(2),
  station.state.patientsTreated.add(1),
];
station.on("treatPatient", treatPatient).precondition(station.state.medicalStock.atLeast(2), reconcileTreatPatient);

const makeBeds = [
  station.state.parts.subtract(3),
  station.state.bedSpaces.add(2),
];
const reconcileMakeBeds = [
  station.state.parts.subtractClamped(3),
  station.state.bedSpaces.add(2),
];
station.on("makeBeds", makeBeds).precondition(station.state.parts.atLeast(3), reconcileMakeBeds);

const stormDamage = [
  station.state.integrity.subtractClamped(18),
  station.state.bedSpaces.subtractClamped(2),
];
station.on("stormDamage", stormDamage).precondition(station.state.integrity.atLeast(0), stormDamage);

const patchRoof = [
  station.state.scrap.subtract(6),
  station.state.integrity.add(20),
];
const reconcilePatchRoof = [
  station.state.scrap.subtractClamped(6),
  station.state.integrity.add(20),
];
station.on("patchRoof", patchRoof).precondition(station.state.scrap.atLeast(6), reconcilePatchRoof);

const acceptFoodCrate = [
  station.state.rations.add(12),
];
station.on("acceptFoodCrate", acceptFoodCrate).precondition(station.state.rations.atLeast(0), acceptFoodCrate);

const dispatchRations = [
  station.state.rations.subtract(8),
  station.state.supplyCrates.add(1),
];
const reconcileDispatchRations = [
  station.state.rations.subtractClamped(8),
  station.state.supplyCrates.add(1),
];
station.on("dispatchRations", dispatchRations)
  .precondition(station.state.rations.atLeast(8), reconcileDispatchRations);

station.on("logInspection", station.state.inspections.add(1));
station.on("installBeacon", station.state.beaconInstalled.raise());
station.on("fileCertification", root.state.sheltersCertified.add(1));

export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player, station] });
