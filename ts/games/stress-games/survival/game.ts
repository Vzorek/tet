import { defineGame, definePackage, deviceClass, literal, event, random, setup, Flag, Sum, number } from "../../authoring.js";

const game = defineGame({
  params: {
    season: setup.number({ min: 0, max: 15 }),
  },
  state: {
    local: {
      repairBudget: number({ min: 0, max: 400 }, 40),
      radioRadius: number({ min: 0, max: 100 }, 60),
      stormLevel: number({ min: 0, max: 100 }, 0),
      airQuality: number({ min: 0, max: 100 }, 100),
      daysElapsed: number({ min: 0, max: 1000 }, 0),
      reliefStock: number({ min: 0, max: 400 }, 60),
      gridPower: number({ min: 0, max: 100 }, 80),
      floodDepth: number({ min: 0, max: 100 }, 0),
      smokeDensity: number({ min: 0, max: 100 }, 0),
    },
    global: {
      routesMapped: Sum(),
      sheltersCertified: Sum(),
      evacuationOpen: Flag(),
    },
  },
});

const advanceDay = [
  game.state.local.daysElapsed.add(1),
  game.state.local.airQuality.subtractClamped(2),
];
game.on("advanceDay", advanceDay);

const stormWarning = [
  game.state.local.stormLevel.add(25),
  game.state.local.radioRadius.subtractClamped(15),
  game.state.local.airQuality.subtractClamped(10),
];
game.on("stormWarning", stormWarning);

const stormPasses = [
  game.state.local.stormLevel.subtractClamped(25),
  game.state.local.smokeDensity.subtractClamped(12),
  game.state.local.airQuality.add(10),
];
game.on("stormPasses", stormPasses);

const flashFlood = [
  game.state.local.floodDepth.add(20),
  game.state.local.gridPower.subtractClamped(10),
];
game.on("flashFlood", flashFlood).precondition(game.state.local.stormLevel.atLeast(10));

const drainFloodwater = [
  game.state.local.floodDepth.subtract(10),
  game.state.local.airQuality.add(5),
];
game.on("drainFloodwater", drainFloodwater).precondition(game.state.local.floodDepth.atLeast(10));

const receiveRelief = [
  game.state.local.reliefStock.add(20),
];
game.on("receiveRelief", receiveRelief);

const releaseRelief = [
  game.state.local.reliefStock.subtract(15),
];
game.on("releaseRelief", releaseRelief).precondition(game.state.local.reliefStock.atLeast(15));

const restoreGrid = [
  game.state.local.repairBudget.subtract(10),
  game.state.local.gridPower.add(20),
];
game.on("restoreGrid", restoreGrid).precondition(game.state.local.repairBudget.atLeast(10));

const gridFailure = [
  game.state.local.gridPower.subtractClamped(30),
  game.state.local.radioRadius.subtractClamped(10),
];
game.on("gridFailure", gridFailure);

const collectRepairGrant = [
  game.state.local.repairBudget.add(15),
];
game.on("collectRepairGrant", collectRepairGrant);

const boostRadio = [
  game.state.local.gridPower.subtract(10),
  game.state.local.radioRadius.add(15),
];
game.on("boostRadio", boostRadio).precondition(game.state.local.gridPower.atLeast(10));

const airborneDust = [
  game.state.local.smokeDensity.add(20),
  game.state.local.airQuality.subtractClamped(15),
];
game.on("airborneDust", airborneDust);

const player = deviceClass({
  name: "player",
  params: {
    team: setup.number({ min: 0, max: 7 }),
    carrySkill: setup.random.u32(3, 8),
    healthLimit: literal.number(100),
  },
  state: {
    local: {
      fuel: number({ min: 0, max: 100 }, 10),
      health: number({ min: 0, max: 100 }, 100),
      hydration: number({ min: 0, max: 100 }, 75),
      ore: number(),
      food: number(10),
      scrap: number(),
      tools: number({ min: 0, max: 100 }, 0),
      medicine: number({ min: 0, max: 100 }, 0),
      water: number({ min: 0, max: 100 }, 12),
      parts: number({ min: 0, max: 100 }, 5),
    },
    neighborhood: {
      sectorsSurveyed: number(),
      campSupplies: number(),
      radioCharge: number({ min: 0, max: 100 }, 20),
      shelterReady: Flag(),
    },
    global: {
      rescues: number({ min: 0, max: 1000 }, 0),
      fieldNotes: Sum(),
    },
  },
});

const exploration = player.input("explore", {
  fuelCost: event.u32(1, 8),
  routeSupplies: event.list(2, event.u32(0, 10)),
  finds: random.list(3, random.u32(2, 6)),
});

const explorationFinds = [
  player.state.local.ore.add(exploration.finds.at(0)),
  player.state.local.food.add(exploration.finds.at(1)),
  player.state.local.scrap.add(exploration.finds.at(2)),
  player.state.neighborhood.campSupplies.add(exploration.routeSupplies.at(0)),
  player.state.neighborhood.campSupplies.add(exploration.routeSupplies.at(1)),
  player.state.neighborhood.sectorsSurveyed.add(1),
];
player.on(exploration, [player.state.local.fuel.subtract(exploration.fuelCost), explorationFinds])
  .precondition(player.state.local.fuel.atLeast(exploration.fuelCost), [player.state.local.fuel.subtractClamped(exploration.fuelCost), explorationFinds]);

const drainFuel = [
  player.state.local.fuel.subtractClamped(100),
];
player.on("drainFuel", drainFuel).precondition(player.state.local.fuel.atLeast(0), drainFuel);

const refuel = [
  player.state.local.fuel.add(10),
];
player.on("refuel", refuel).precondition(player.state.local.fuel.atLeast(0), refuel);

const eatRation = [
  player.state.local.food.subtract(2),
  player.state.local.health.add(6),
];
const reconcileEatRation = [
  player.state.local.food.subtractClamped(2),
  player.state.local.health.add(6),
];
player.on("eatRation", eatRation).precondition(player.state.local.food.atLeast(2), reconcileEatRation);

const drinkWater = [
  player.state.local.water.subtract(3),
  player.state.local.hydration.add(15),
];
const reconcileDrinkWater = [
  player.state.local.water.subtractClamped(3),
  player.state.local.hydration.add(15),
];
player.on("drinkWater", drinkWater).precondition(player.state.local.water.atLeast(3), reconcileDrinkWater);

const fillBottle = [
  player.state.local.water.add(8),
];
player.on("fillBottle", fillBottle).precondition(player.state.local.water.atLeast(0), fillBottle);

const heatExposure = [
  player.state.local.health.subtractClamped(12),
  player.state.local.hydration.subtractClamped(18),
];
player.on("heatExposure", heatExposure).precondition(player.state.local.health.atLeast(0), heatExposure);

const treatWound = [
  player.state.local.medicine.subtract(1),
  player.state.local.health.add(20),
];
const reconcileTreatWound = [
  player.state.local.medicine.subtractClamped(1),
  player.state.local.health.add(20),
];
player.on("treatWound", treatWound).precondition(player.state.local.medicine.atLeast(1), reconcileTreatWound);

const assembleTool = [
  player.state.local.scrap.subtract(5),
  player.state.local.tools.add(1),
];
const reconcileAssembleTool = [
  player.state.local.scrap.subtractClamped(5),
  player.state.local.tools.add(1),
];
player.on("assembleTool", assembleTool).precondition(player.state.local.scrap.atLeast(5), reconcileAssembleTool);

const salvageParts = [
  player.state.local.tools.subtract(1),
  player.state.local.parts.add(player.params.carrySkill),
];
const reconcileSalvageParts = [
  player.state.local.tools.subtractClamped(1),
  player.state.local.parts.add(player.params.carrySkill),
];
player.on("salvageParts", salvageParts).precondition(player.state.local.tools.atLeast(1), reconcileSalvageParts);

const repairRadio = [
  player.state.local.parts.subtract(3),
  player.state.neighborhood.radioCharge.add(20),
];
const reconcileRepairRadio = [
  player.state.local.parts.subtractClamped(3),
  player.state.neighborhood.radioCharge.add(20),
];
player.on("repairRadio", repairRadio).precondition(player.state.local.parts.atLeast(3), reconcileRepairRadio);

const transmitRescue = [
  player.state.neighborhood.radioCharge.subtract(8),
  player.state.global.rescues.add(1),
];
const reconcileTransmitRescue = [
  player.state.neighborhood.radioCharge.subtractClamped(8),
  player.state.global.rescues.add(1),
];
player.on("transmitRescue", transmitRescue).precondition(player.state.neighborhood.radioCharge.atLeast(8), reconcileTransmitRescue);

const cacheFood = [
  player.state.local.food.subtract(4),
  player.state.neighborhood.campSupplies.add(4),
];
const reconcileCacheFood = [
  player.state.local.food.subtractClamped(4),
  player.state.neighborhood.campSupplies.add(4),
];
player.on("cacheFood", cacheFood).precondition(player.state.local.food.atLeast(4), reconcileCacheFood);

const tradeOre = [
  player.state.local.ore.subtract(6),
  player.state.local.medicine.add(2),
];
const reconcileTradeOre = [
  player.state.local.ore.subtractClamped(6),
  player.state.local.medicine.add(2),
];
player.on("tradeOre", tradeOre).precondition(player.state.local.ore.atLeast(6), reconcileTradeOre);

const shelterRest = [
  player.state.neighborhood.campSupplies.subtract(2),
  player.state.local.health.add(12),
];
const reconcileShelterRest = [
  player.state.neighborhood.campSupplies.subtractClamped(2),
  player.state.local.health.add(12),
];
player.on("shelterRest", shelterRest).precondition(player.state.neighborhood.campSupplies.atLeast(2), reconcileShelterRest);

player.on("publishNotes", player.state.global.fieldNotes.add(1)).precondition(player.state.global.fieldNotes.atLeast(0), player.state.global.fieldNotes.add(1));
player.on("reportMappedRoute", game.state.global.routesMapped.add(1));
player.on("markShelterReady", player.state.neighborhood.shelterReady.raise()).precondition(player.state.neighborhood.shelterReady.atLeast(0), player.state.neighborhood.shelterReady.raise());

const station = deviceClass({
  name: "station",
  params: {
    district: setup.number({ min: 0, max: 15 }),
    filterEfficiency: setup.random.u32(5, 10),
  },
  state: {
    local: {
      rawWater: number({ min: 0, max: 1000 }, 40),
      power: number({ min: 0, max: 100 }, 55),
      filters: number({ min: 0, max: 100 }, 12),
      scrap: number({ min: 0, max: 1000 }, 20),
      parts: number({ min: 0, max: 100 }, 12),
    },
    neighborhood: {
      cleanWater: number({ min: 0, max: 1000 }, 20),
      medicalStock: number({ min: 0, max: 100 }, 12),
      bedSpaces: number({ min: 0, max: 100 }, 8),
      rations: number({ min: 0, max: 1000 }, 10),
      beaconInstalled: Flag(),
    },
    global: {
      integrity: number({ min: 0, max: 100 }, 100),
      patientsTreated: number({ min: 0, max: 1000 }, 0),
      supplyCrates: number({ min: 0, max: 1000 }, 0),
      inspections: Sum(),
    },
  },
});

const collectRain = [
  station.state.local.rawWater.add(14),
];
station.on("collectRain", collectRain).precondition(station.state.local.rawWater.atLeast(0), collectRain);

const purifyWater = [
  station.state.local.filters.subtract(1),
  station.state.local.rawWater.subtractClamped(8),
  station.state.neighborhood.cleanWater.add(station.params.filterEfficiency),
];
const reconcilePurifyWater = [
  station.state.local.filters.subtractClamped(1),
  station.state.local.rawWater.subtractClamped(8),
  station.state.neighborhood.cleanWater.add(station.params.filterEfficiency),
];
station.on("purifyWater", purifyWater).precondition(station.state.local.filters.atLeast(1), reconcilePurifyWater);

const deliverWater = [
  station.state.neighborhood.cleanWater.subtract(8),
  station.state.global.supplyCrates.add(1),
];
const reconcileDeliverWater = [
  station.state.neighborhood.cleanWater.subtractClamped(8),
  station.state.global.supplyCrates.add(1),
];
station.on("deliverWater", deliverWater).precondition(station.state.neighborhood.cleanWater.atLeast(8), reconcileDeliverWater);

const installFilters = [
  station.state.local.scrap.subtract(10),
  station.state.local.filters.add(4),
];
const reconcileInstallFilters = [
  station.state.local.scrap.subtractClamped(10),
  station.state.local.filters.add(4),
];
station.on("installFilters", installFilters).precondition(station.state.local.scrap.atLeast(10), reconcileInstallFilters);

const chargeStorage = [
  station.state.local.power.add(20),
];
station.on("chargeStorage", chargeStorage).precondition(station.state.local.power.atLeast(0), chargeStorage);

const refrigerateMedicine = [
  station.state.local.power.subtract(5),
  station.state.neighborhood.medicalStock.add(4),
];
const reconcileRefrigerateMedicine = [
  station.state.local.power.subtractClamped(5),
  station.state.neighborhood.medicalStock.add(4),
];
station.on("refrigerateMedicine", refrigerateMedicine)
  .precondition(station.state.local.power.atLeast(5), reconcileRefrigerateMedicine);

const treatPatient = [
  station.state.neighborhood.medicalStock.subtract(2),
  station.state.global.patientsTreated.add(1),
];
const reconcileTreatPatient = [
  station.state.neighborhood.medicalStock.subtractClamped(2),
  station.state.global.patientsTreated.add(1),
];
station.on("treatPatient", treatPatient).precondition(station.state.neighborhood.medicalStock.atLeast(2), reconcileTreatPatient);

const makeBeds = [
  station.state.local.parts.subtract(3),
  station.state.neighborhood.bedSpaces.add(2),
];
const reconcileMakeBeds = [
  station.state.local.parts.subtractClamped(3),
  station.state.neighborhood.bedSpaces.add(2),
];
station.on("makeBeds", makeBeds).precondition(station.state.local.parts.atLeast(3), reconcileMakeBeds);

const stormDamage = [
  station.state.global.integrity.subtractClamped(18),
  station.state.neighborhood.bedSpaces.subtractClamped(2),
];
station.on("stormDamage", stormDamage).precondition(station.state.global.integrity.atLeast(0), stormDamage);

const patchRoof = [
  station.state.local.scrap.subtract(6),
  station.state.global.integrity.add(20),
];
const reconcilePatchRoof = [
  station.state.local.scrap.subtractClamped(6),
  station.state.global.integrity.add(20),
];
station.on("patchRoof", patchRoof).precondition(station.state.local.scrap.atLeast(6), reconcilePatchRoof);

const acceptFoodCrate = [
  station.state.neighborhood.rations.add(12),
];
station.on("acceptFoodCrate", acceptFoodCrate).precondition(station.state.neighborhood.rations.atLeast(0), acceptFoodCrate);

const dispatchRations = [
  station.state.neighborhood.rations.subtract(8),
  station.state.global.supplyCrates.add(1),
];
const reconcileDispatchRations = [
  station.state.neighborhood.rations.subtractClamped(8),
  station.state.global.supplyCrates.add(1),
];
station.on("dispatchRations", dispatchRations)
  .precondition(station.state.neighborhood.rations.atLeast(8), reconcileDispatchRations);

station.on("logInspection", station.state.global.inspections.add(1)).precondition(station.state.global.inspections.atLeast(0), station.state.global.inspections.add(1));
station.on("installBeacon", station.state.neighborhood.beaconInstalled.raise()).precondition(station.state.neighborhood.beaconInstalled.atLeast(0), station.state.neighborhood.beaconInstalled.raise());
station.on("fileCertification", game.state.global.sheltersCertified.add(1));

player.on("openEvacuation", game.state.global.evacuationOpen.raise());

export default definePackage({ root: "full", corrections: "liveCorrections", classes: [player, station] });
