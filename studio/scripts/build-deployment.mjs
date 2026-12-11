import { spawnSync } from 'node:child_process';
import { mkdir } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
const root = fileURLToPath(new URL('../', import.meta.url));
await mkdir(root + 'public/deployment-core', { recursive: true });
const result = spawnSync(process.env.EMXX || 'em++', [
  ...['root_wasm', 'root', 'stream_console'].map(name => root + `../admin/src/${name}.cpp`),
  '-I' + root + '../admin/include', '-I' + root + '../tet/include',
  '-std=c++20', '-O2', '-fexceptions', '--no-entry',
  '-sASYNCIFY=1', '-sASYNCIFY_STACK_SIZE=65536', '-sMODULARIZE=1', '-sEXPORT_ES6=1', '-sENVIRONMENT=web,node',
  '-sALLOW_MEMORY_GROWTH=1', '-sSTACK_SIZE=1048576', '-sDISABLE_EXCEPTION_CATCHING=0',
  '-sEXPORTED_FUNCTIONS=["_root_execute","_malloc","_free"]',
  '-sEXPORTED_RUNTIME_METHODS=["ccall","stringToNewUTF8"]',
  '-o', root + 'public/deployment-core/root.js',
], { stdio: 'inherit' });
if (result.error) throw result.error;
if (result.status !== 0) process.exit(result.status ?? 1);
