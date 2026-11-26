// esbuild resolves modules; TypeScript lowers the resulting script to ES5.
// Neither tool supplies missing builtins: runtime.js uses mQuickJS's subset.
export function lowerScript(ts, source) {
  return ts.transpileModule(source, { compilerOptions: {
    target: ts.ScriptTarget.ES5, module: ts.ModuleKind.None,
    downlevelIteration: false, removeComments: false,
  } }).outputText;
}
export const runtimeExports = [
  'LVar', 'defineState', 'configuredChoice', 'defineDeviceClass', 'operations',
  'seconds', 'minutes', 'since', 'elapsed', 'every', 'total', 'all', 'render', 'defineAdapter',
];
export function firmwareInterfacePlugin() {
  return { name: 'tet-firmware-interface', setup(b) {
    b.onResolve({ filter: /(\/interface|^tet)$/ }, () => ({ path: 'tet', namespace: 'firmware' }));
    b.onLoad({ filter: /.*/, namespace: 'firmware' }, () => ({
      contents: runtimeExports.map(name => `export var ${name} = __tet.${name};`).join('\n'), loader: 'js',
    }));
  } };
}
