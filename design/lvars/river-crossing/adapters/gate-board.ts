import { defineAdapter } from '../../interface';
import type { GateOutput } from '../shared/contracts';

defineAdapter<never, never, GateOutput, GateOutput>({ inputs: {}, render: output => ({ ...output }) });
