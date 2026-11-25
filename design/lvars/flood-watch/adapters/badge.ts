import { defineAdapter } from '../../interface';
import type { BadgeEvent, BadgeOutput } from '../shared/contracts';

defineAdapter<'key1Pressed' | 'key2Pressed', BadgeEvent, BadgeOutput, BadgeOutput & { paused: boolean }>({
  inputs: { key1Pressed: 'becameScout', key2Pressed: 'becameRanger' },
  render: (output, game) => ({ ...output, paused: game.paused }),
});
