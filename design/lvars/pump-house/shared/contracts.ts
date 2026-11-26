export type PumpEvent = 'switchedOn';
export type PumpOutput = { pump: 'on' | 'off' };
export type WellEvent = 'bucketFilled';
export type BoilerEvent = 'lit';
export type GaugeOutput = { half: boolean; full: boolean; hot: boolean; steam: boolean; evening: boolean };
