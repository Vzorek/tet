import { defineAdapter } from '../../interface';
defineAdapter<'buttonPressed', 'reached', Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'reached' }, render: () => ({}),
});
