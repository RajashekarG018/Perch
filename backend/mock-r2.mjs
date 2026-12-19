// Local integration tests only. Models R2 read-after-write, conditional ETags,
// prefix listings and immutable byte snapshots. No external dependencies.
import {createHash} from 'node:crypto';
export class MockR2 {
  objects = new Map();
  checks=0;
  async get(key) {
    const file=this.objects.get(key);
    if(!file)return null;
    const bytes=file.bytes;
    return {...file, body:bytes.slice(), json:async()=>JSON.parse(new TextDecoder().decode(bytes))};
  }
  async put(key,value,opts={}) {
    const current=this.objects.get(key), condition=opts.onlyIf;
    if(condition?.get?.('If-None-Match')==='*'&&current)return null;
    if(condition?.etagMatches && condition.etagMatches!==current?.etag)return null;
    const bytes=typeof value==='string'?new TextEncoder().encode(value):new Uint8Array(value);
    const file={key,bytes,etag:createHash('sha256').update(bytes).digest('hex'),size:bytes.length,uploaded:new Date(Date.now())};
    this.objects.set(key,file);
    return {key,etag:file.etag,size:file.size};
  }
  async list({prefix,limit=1000,cursor=''}) {
    const all=Array.from(this.objects.keys()).filter(k=>k.startsWith(prefix)&&k>cursor).sort();
    const objects=all.slice(0,limit).map(k=>{
      const {bytes,...props}=this.objects.get(k);return props;
    });
    return {objects,truncated:all.length>limit,cursor:objects.at(-1)?.key};
  }
  async delete(keys) {
    for (const key of [keys].flat()) this.objects.delete(key);
  }
}
