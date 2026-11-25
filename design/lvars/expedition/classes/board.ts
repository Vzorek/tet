import { all, defineDeviceClass, render } from '../../interface';
import { state } from '../shared/state';

const board = defineDeviceClass('board', { events: [] });
board.render({
  alarm: render.choose(state.alarm.raised(), 'on', 'off'),
  checkpointGate: render.choose(state.checkpoint.atLeast(3), 'open', 'closed'),
  supplyDepot: render.choose(state.supplies.atLeast(6), 'open', 'closed'),
  extraction: render.choose(
    all(state.checkpoint.atLeast(3), state.supplies.atLeast(6)),
    'ready', 'waiting',
  ),
});
