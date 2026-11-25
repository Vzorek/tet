import { defineAdapter } from '../../interface';
defineAdapter<'buttonPressed', 'alarmPressed', Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'alarmPressed' }, render: () => ({}),
});
