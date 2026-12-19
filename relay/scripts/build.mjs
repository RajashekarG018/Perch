import { readFile, mkdir, writeFile } from 'node:fs/promises';
const root = new URL('../',import.meta.url);
const read = path => readFile(new URL(path,root),'utf8');
const entries = [
  ['/', '../phone/index.html','text/html; charset=utf-8'],
  ['/app.css','../phone/app.css','text/css; charset=utf-8'],
  ['/app.mjs','../phone/app.mjs','text/javascript; charset=utf-8'],
  ['/mobile.mjs','../clients/mobile.mjs','text/javascript; charset=utf-8']
];
const assets = Object.fromEntries(await Promise.all(entries.map(async ([route,path,type])=>[route,{type,body:await read(path)}])));
const backend = await read('../backend/api.mjs');
const worker = await read('worker/index.js');
// Keep accountless builds isolated from the original Sites deployment.
await mkdir(new URL('accountless/server/',root),{recursive:true});
await writeFile(new URL('accountless/server/index.js',root),backend+'\nconst ASSETS = '+JSON.stringify(assets)+';\n'+worker);
console.log('Built accountless/server/index.js');
