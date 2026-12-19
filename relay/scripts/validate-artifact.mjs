import assert from 'node:assert/strict';
import worker from '../accountless/server/index.js';
for (const [path,type] of [['/','text/html'],['/app.css','text/css'],['/app.mjs','text/javascript'],['/mobile.mjs','text/javascript']]) {
  const response=await worker.fetch(new Request('https://private.example'+path),{});
  assert.equal(response.status,200);
  assert.ok(response.headers.get('content-type').startsWith(type));
  const content=await response.text();
  assert.ok(content.length);
  assert.doesNotMatch(content,/ChatGPT|sign[- ]in|OAI-Sites-Authorization/i);
  assert.equal(response.headers.get('referrer-policy'),'no-referrer');
  assert.match(response.headers.get('content-security-policy'),/frame-ancestors 'none'/);
  assert.equal(response.headers.get('access-control-allow-origin'),null);
}
assert.equal((await worker.fetch(new Request('https://private.example/api/status'),{})).status,503);
console.log('Artifact routes and configuration checks passed.');
