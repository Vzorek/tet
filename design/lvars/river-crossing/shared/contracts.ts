export type BridgeEvent = 'built';
export type CampEvent = 'becameScouts' | 'becameRangers';
export type GateOutput = { route: 'open' | 'closed'; patrols: 'ready' | 'training'; gate: 'open' | 'closed' };
