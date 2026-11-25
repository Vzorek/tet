export type ControlEvent = 'warned';
export type BridgeEvent = 'built';
export type BridgeOutput = { village: 'reachable' | 'cut-off' };
export type DepotEvent = 'filled';
export type DepotOutput = { sandbags: 'enough' | 'missing' };
export type BeaconEvent = 'lit';
export type BeaconOutput = { beacon: 'lit' | 'dark' };
export type GaugeEvent = 'measured';
export type BadgeEvent = 'becameScout' | 'becameRanger';
export type BadgeOutput = {
  sandbags: boolean; beacons: boolean; trained: boolean;
  route: boolean; water: boolean; warned: boolean; saved: boolean;
};
export type DamOutput = { dam: 'sealed' | 'open' };
export type SirenOutput = { village: 'evacuated' | 'in-danger' };
export type ChestOutput = { lock: 'unlocked' | 'locked' };
