import fs from 'node:fs';
import path from 'node:path';
import { createRequire } from 'node:module';
import { lowerScript, runtimeExports } from './mquickjs.mjs';
const [output, modulesDir] = process.argv.slice(2);
const require = createRequire(modulesDir ? path.join(path.resolve(modulesDir), '../package.json') : import.meta.url);
const { build } = require('esbuild');
const ts = require('typescript');
const nativeNames = ['choice', 'defineState', 'className', 'install', 'timed', 'observe'];
const result = await build({
  stdin: { contents: `import { ${runtimeExports.join(', ')} } from './runtime.js'; __tet = { ${runtimeExports.join(', ')} };`, resolveDir: new URL('.', import.meta.url).pathname },
  banner: { js: 'var __tet;' },
  bundle: true, write: false, format: 'iife', target: 'esnext', platform: 'neutral',
  plugins: [{ name: 'native-exports', setup(b) {
    b.onResolve({ filter: /^tet-native$/ }, () => ({ path: 'native', namespace: 'native' }));
    b.onLoad({ filter: /.*/, namespace: 'native' }, () => ({
      contents: nativeNames.map(name => `export var ${name} = __mjaculusModules['tet-native'].${name};`).join('\n'),
    }));
  } }],
});
const source = lowerScript(ts, result.outputFiles[0].text);
if (source.includes(')tet_runtime"')) throw Error('runtime contains the C++ raw-string delimiter');
fs.mkdirSync(path.dirname(output), { recursive: true });
fs.writeFileSync(output, `#pragma once\n#include <string_view>\nnamespace bricks::tet::detail {\ninline constexpr std::string_view runtime_source = R"tet_runtime(${source})tet_runtime";\n}\n`);
