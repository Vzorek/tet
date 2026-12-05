import {
  definePackage, DeviceClass, environment, event, global, local, neighborhood, object, random, sequence, setup,
} from "../../authoring.js";

const root = new DeviceClass("root", {
  info: object({
    season: global.number({ min: 0, max: 15 }, setup.fromBundle("season")),
  }),
  state: object({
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
  }),
}, { singleton: true });

const advanceDay = sequence(
  root.state.daysElapsed.add(1),
  root.state.airQuality.subtractClamped(2),
);
root.registerEvent("advanceDay", root.state.daysElapsed.atLeast(0), advanceDay, advanceDay);

const stormWarning = sequence(
  root.state.stormLevel.add(25),
  root.state.radioRadius.subtractClamped(15),
  root.state.airQuality.subtractClamped(10),
);
root.registerEvent("stormWarning", root.state.stormLevel.atLeast(0), stormWarning, stormWarning);

const stormPasses = sequence(
  root.state.stormLevel.subtractClamped(25),
  root.state.smokeDensity.subtractClamped(12),
  root.state.airQuality.add(10),
);
root.registerEvent("stormPasses", root.state.stormLevel.atLeast(0), stormPasses, stormPasses);

const flashFlood = sequence(
  root.state.floodDepth.add(20),
  root.state.gridPower.subtractClamped(10),
);
const reconcileFlashFlood = sequence(
  root.state.floodDepth.add(20),
  root.state.gridPower.subtractClamped(10),
);
root.registerEvent("flashFlood", root.state.stormLevel.atLeast(10), flashFlood, reconcileFlashFlood);

const drainFloodwater = sequence(
  root.state.floodDepth.subtract(10),
  root.state.airQuality.add(5),
);
const reconcileDrainFloodwater = sequence(
  root.state.floodDepth.subtractClamped(10),
  root.state.airQuality.add(5),
);
root.registerEvent("drainFloodwater", root.state.floodDepth.atLeast(10), drainFloodwater, reconcileDrainFloodwater);

const receiveRelief = sequence(
  root.state.reliefStock.add(20),
);
root.registerEvent("receiveRelief", root.state.daysElapsed.atLeast(0), receiveRelief, receiveRelief);

const releaseRelief = sequence(
  root.state.reliefStock.subtract(15),
);
const reconcileReleaseRelief = sequence(
  root.state.reliefStock.subtractClamped(15),
);
root.registerEvent("releaseRelief", root.state.reliefStock.atLeast(15), releaseRelief, reconcileReleaseRelief);

const restoreGrid = sequence(
  root.state.repairBudget.subtract(10),
  root.state.gridPower.add(20),
);
const reconcileRestoreGrid = sequence(
  root.state.repairBudget.subtractClamped(10),
  root.state.gridPower.add(20),
);
root.registerEvent("restoreGrid", root.state.repairBudget.atLeast(10), restoreGrid, reconcileRestoreGrid);

const gridFailure = sequence(
  root.state.gridPower.subtractClamped(30),
  root.state.radioRadius.subtractClamped(10),
);
root.registerEvent("gridFailure", root.state.gridPower.atLeast(0), gridFailure, gridFailure);

const collectRepairGrant = sequence(
  root.state.repairBudget.add(15),
);
root.registerEvent("collectRepairGrant", root.state.repairBudget.atLeast(0), collectRepairGrant, collectRepairGrant);

const boostRadio = sequence(
  root.state.gridPower.subtract(10),
  root.state.radioRadius.add(15),
);
const reconcileBoostRadio = sequence(
  root.state.gridPower.subtractClamped(10),
  root.state.radioRadius.add(15),
);
root.registerEvent("boostRadio", root.state.gridPower.atLeast(10), boostRadio, reconcileBoostRadio);

const airborneDust = sequence(
  root.state.smokeDensity.add(20),
  root.state.airQuality.subtractClamped(15),
);
root.registerEvent("airborneDust", root.state.airQuality.atLeast(0), airborneDust, airborneDust);

root.registerEvent("recordRoute", root.state.routesMapped.add(1));
root.registerEvent("certifyShelter", root.state.sheltersCertified.add(1));
root.registerEvent("openEvacuation", root.state.evacuationOpen.raise());

const player = new DeviceClass("player", {
  info: object({
    team: neighborhood.number({ min: 0, max: 7 }, setup.fromBundle("team")),
    carrySkill: local.number({ min: 0, max: 8 }, setup.random.u32(3, 8)),
    healthLimit: global.number({ min: 0, max: 100 }, 100),
  }),
  state: object({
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
  }),
});

const exploration = event.capture({
  fuelCost: event.u32(1, 8),
  routeSupplies: event.list(2, event.u32(0, 10)),
  finds: random.list(3, random.u32(2, 6)),
});

const explorationFinds = sequence(
  player.state.ore.add(exploration.finds.at(0)),
  player.state.food.add(exploration.finds.at(1)),
  player.state.scrap.add(exploration.finds.at(2)),
  player.state.campSupplies.add(exploration.routeSupplies.at(0)),
  player.state.campSupplies.add(exploration.routeSupplies.at(1)),
  player.state.sectorsSurveyed.add(1),
);
player.registerEvent(
  "explore", exploration, player.state.fuel.atLeast(exploration.fuelCost),
  sequence(player.state.fuel.subtract(exploration.fuelCost), explorationFinds),
  sequence(player.state.fuel.subtractClamped(exploration.fuelCost), explorationFinds),
);

const drainFuel = sequence(
  player.state.fuel.subtractClamped(100),
);
player.registerEvent("drainFuel", player.state.fuel.atLeast(0), drainFuel, drainFuel);

const refuel = sequence(
  player.state.fuel.add(10),
);
player.registerEvent("refuel", player.state.fuel.atLeast(0), refuel, refuel);

const eatRation = sequence(
  player.state.food.subtract(2),
  player.state.health.add(6),
);
const reconcileEatRation = sequence(
  player.state.food.subtractClamped(2),
  player.state.health.add(6),
);
player.registerEvent("eatRation", player.state.food.atLeast(2), eatRation, reconcileEatRation);

const drinkWater = sequence(
  player.state.water.subtract(3),
  player.state.hydration.add(15),
);
const reconcileDrinkWater = sequence(
  player.state.water.subtractClamped(3),
  player.state.hydration.add(15),
);
player.registerEvent("drinkWater", player.state.water.atLeast(3), drinkWater, reconcileDrinkWater);

const fillBottle = sequence(
  player.state.water.add(8),
);
player.registerEvent("fillBottle", player.state.water.atLeast(0), fillBottle, fillBottle);

const heatExposure = sequence(
  player.state.health.subtractClamped(12),
  player.state.hydration.subtractClamped(18),
);
player.registerEvent("heatExposure", player.state.health.atLeast(0), heatExposure, heatExposure);

const treatWound = sequence(
  player.state.medicine.subtract(1),
  player.state.health.add(20),
);
const reconcileTreatWound = sequence(
  player.state.medicine.subtractClamped(1),
  player.state.health.add(20),
);
player.registerEvent("treatWound", player.state.medicine.atLeast(1), treatWound, reconcileTreatWound);

const assembleTool = sequence(
  player.state.scrap.subtract(5),
  player.state.tools.add(1),
);
const reconcileAssembleTool = sequence(
  player.state.scrap.subtractClamped(5),
  player.state.tools.add(1),
);
player.registerEvent("assembleTool", player.state.scrap.atLeast(5), assembleTool, reconcileAssembleTool);

const salvageParts = sequence(
  player.state.tools.subtract(1),
  player.state.parts.add(player.info.carrySkill),
);
const reconcileSalvageParts = sequence(
  player.state.tools.subtractClamped(1),
  player.state.parts.add(player.info.carrySkill),
);
player.registerEvent("salvageParts", player.state.tools.atLeast(1), salvageParts, reconcileSalvageParts);

const repairRadio = sequence(
  player.state.parts.subtract(3),
  player.state.radioCharge.add(20),
);
const reconcileRepairRadio = sequence(
  player.state.parts.subtractClamped(3),
  player.state.radioCharge.add(20),
);
player.registerEvent("repairRadio", player.state.parts.atLeast(3), repairRadio, reconcileRepairRadio);

const transmitRescue = sequence(
  player.state.radioCharge.subtract(8),
  player.state.rescues.add(1),
);
const reconcileTransmitRescue = sequence(
  player.state.radioCharge.subtractClamped(8),
  player.state.rescues.add(1),
);
player.registerEvent("transmitRescue", player.state.radioCharge.atLeast(8), transmitRescue, reconcileTransmitRescue);

const cacheFood = sequence(
  player.state.food.subtract(4),
  player.state.campSupplies.add(4),
);
const reconcileCacheFood = sequence(
  player.state.food.subtractClamped(4),
  player.state.campSupplies.add(4),
);
player.registerEvent("cacheFood", player.state.food.atLeast(4), cacheFood, reconcileCacheFood);

const tradeOre = sequence(
  player.state.ore.subtract(6),
  player.state.medicine.add(2),
);
const reconcileTradeOre = sequence(
  player.state.ore.subtractClamped(6),
  player.state.medicine.add(2),
);
player.registerEvent("tradeOre", player.state.ore.atLeast(6), tradeOre, reconcileTradeOre);

const shelterRest = sequence(
  player.state.campSupplies.subtract(2),
  player.state.health.add(12),
);
const reconcileShelterRest = sequence(
  player.state.campSupplies.subtractClamped(2),
  player.state.health.add(12),
);
player.registerEvent("shelterRest", player.state.campSupplies.atLeast(2), shelterRest, reconcileShelterRest);

player.registerEvent("publishNotes", player.state.fieldNotes.add(1));
player.registerEvent("reportMappedRoute", root.state.routesMapped.add(1));
player.registerEvent("markShelterReady", player.state.shelterReady.raise());

const station = new DeviceClass("station", {
  info: object({
    district: neighborhood.number({ min: 0, max: 15 }, setup.fromBundle("district")),
    filterEfficiency: local.number({ min: 0, max: 10 }, setup.random.u32(5, 10)),
  }),
  state: object({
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
  }),
});

const collectRain = sequence(
  station.state.rawWater.add(14),
);
station.registerEvent("collectRain", station.state.rawWater.atLeast(0), collectRain, collectRain);

const purifyWater = sequence(
  station.state.filters.subtract(1),
  station.state.rawWater.subtractClamped(8),
  station.state.cleanWater.add(station.info.filterEfficiency),
);
const reconcilePurifyWater = sequence(
  station.state.filters.subtractClamped(1),
  station.state.rawWater.subtractClamped(8),
  station.state.cleanWater.add(station.info.filterEfficiency),
);
station.registerEvent("purifyWater", station.state.filters.atLeast(1), purifyWater, reconcilePurifyWater);

const deliverWater = sequence(
  station.state.cleanWater.subtract(8),
  station.state.supplyCrates.add(1),
);
const reconcileDeliverWater = sequence(
  station.state.cleanWater.subtractClamped(8),
  station.state.supplyCrates.add(1),
);
station.registerEvent("deliverWater", station.state.cleanWater.atLeast(8), deliverWater, reconcileDeliverWater);

const installFilters = sequence(
  station.state.scrap.subtract(10),
  station.state.filters.add(4),
);
const reconcileInstallFilters = sequence(
  station.state.scrap.subtractClamped(10),
  station.state.filters.add(4),
);
station.registerEvent("installFilters", station.state.scrap.atLeast(10), installFilters, reconcileInstallFilters);

const chargeStorage = sequence(
  station.state.power.add(20),
);
station.registerEvent("chargeStorage", station.state.power.atLeast(0), chargeStorage, chargeStorage);

const refrigerateMedicine = sequence(
  station.state.power.subtract(5),
  station.state.medicalStock.add(4),
);
const reconcileRefrigerateMedicine = sequence(
  station.state.power.subtractClamped(5),
  station.state.medicalStock.add(4),
);
station.registerEvent("refrigerateMedicine", station.state.power.atLeast(5), refrigerateMedicine, reconcileRefrigerateMedicine);

const treatPatient = sequence(
  station.state.medicalStock.subtract(2),
  station.state.patientsTreated.add(1),
);
const reconcileTreatPatient = sequence(
  station.state.medicalStock.subtractClamped(2),
  station.state.patientsTreated.add(1),
);
station.registerEvent("treatPatient", station.state.medicalStock.atLeast(2), treatPatient, reconcileTreatPatient);

const makeBeds = sequence(
  station.state.parts.subtract(3),
  station.state.bedSpaces.add(2),
);
const reconcileMakeBeds = sequence(
  station.state.parts.subtractClamped(3),
  station.state.bedSpaces.add(2),
);
station.registerEvent("makeBeds", station.state.parts.atLeast(3), makeBeds, reconcileMakeBeds);

const stormDamage = sequence(
  station.state.integrity.subtractClamped(18),
  station.state.bedSpaces.subtractClamped(2),
);
station.registerEvent("stormDamage", station.state.integrity.atLeast(0), stormDamage, stormDamage);

const patchRoof = sequence(
  station.state.scrap.subtract(6),
  station.state.integrity.add(20),
);
const reconcilePatchRoof = sequence(
  station.state.scrap.subtractClamped(6),
  station.state.integrity.add(20),
);
station.registerEvent("patchRoof", station.state.scrap.atLeast(6), patchRoof, reconcilePatchRoof);

const acceptFoodCrate = sequence(
  station.state.rations.add(12),
);
station.registerEvent("acceptFoodCrate", station.state.rations.atLeast(0), acceptFoodCrate, acceptFoodCrate);

const dispatchRations = sequence(
  station.state.rations.subtract(8),
  station.state.supplyCrates.add(1),
);
const reconcileDispatchRations = sequence(
  station.state.rations.subtractClamped(8),
  station.state.supplyCrates.add(1),
);
station.registerEvent("dispatchRations", station.state.rations.atLeast(8), dispatchRations, reconcileDispatchRations);

station.registerEvent("logInspection", station.state.inspections.add(1));
station.registerEvent("installBeacon", station.state.beaconInstalled.raise());
station.registerEvent("fileCertification", root.state.sheltersCertified.add(1));

export default definePackage({ root: "full", remoteReconciliation: "always", classes: [root, player, station] });
