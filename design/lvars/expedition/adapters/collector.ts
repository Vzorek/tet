import { defineAdapter } from '../../interface';
defineAdapter<'buttonPressed', 'deposited', Record<string, never>, Record<string, never>>({
  inputs: { buttonPressed: 'deposited' }, render: () => ({}),
});
