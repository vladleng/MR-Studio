import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {normalizeLayout,baselineKey,validAssetPath,normalizeFaderVisual} from './layout-model.mjs';
const root=new URL('../../assets/ui/mr-uds/',import.meta.url);
const base=JSON.parse(readFileSync(new URL('layouts/mr-track-panel-layout-v1.json',root),'utf8'));
const manifest=JSON.parse(readFileSync(new URL('manifest.json',root),'utf8'));
test('approved native geometry preserved',()=>{const result=normalizeLayout(base);for(const [key,p] of Object.entries(base.profiles)){assert.equal(result.profiles[key].height,p.height);for(const e of p.elements){const a=result.profiles[key].elements.find(x=>x.id===e.id);for(const field of ['x','y','w','h','visible'])assert.equal(a[field],e[field]);}}assert.deepEqual(normalizeLayout(result),result);});
test('baseline-specific drafts',()=>{const next=structuredClone(base);next.profiles.medium.elements[0].x++;assert.notEqual(baselineKey(base),baselineKey(next));assert.equal(baselineKey(base),baselineKey(normalizeLayout(base)));});
test('native required controls and bounds',()=>{const invalid=structuredClone(base);invalid.profiles.compact.elements.shift();assert.throws(()=>normalizeLayout(invalid));const outside=structuredClone(base);outside.profiles.medium.elements[0].x=-1;assert.throws(()=>normalizeLayout(outside));});
test('legacy decorative SVG IDs migrated without altering baseline roles',()=>{const next=structuredClone(base);next.profiles.medium.elements.push({id:'svg-old',kind:'asset',x:0,y:0,w:8,h:8,visible:true,assetId:'icons/octicons/star-16'});assert.equal(normalizeLayout(next).profiles.medium.elements.at(-1).id,'medium-svg-old');});
test('all catalog paths and Octicons accepted',()=>{assert.equal(manifest.assets.filter(a=>validAssetPath(a.file)).length,manifest.assets.length);assert.ok(manifest.assets.some(a=>a.pack==='octicons'));assert.equal(validAssetPath('svg/../evil.svg'),false);});

test('current native roles are in every canonical profile and old v1 drafts migrate',()=>{
 for(const [key,p] of Object.entries(base.profiles)){
  for(const role of ['freeze','frozen','color'])assert.ok(p.elements.some(e=>e.id===key+'-'+role));
 }
 const legacy=structuredClone(base);
 for(const p of Object.values(legacy.profiles))p.elements=p.elements.filter(e=>!['freeze','frozen','color'].some(role=>e.id.endsWith('-'+role)));
 assert.deepEqual(normalizeLayout(legacy),normalizeLayout(base));
});
test('color strip permits six px width, other roles do not',()=>{
 const next=structuredClone(base);
 next.profiles.compact.elements.find(e=>e.id==='compact-gain').w=6;
 assert.throws(()=>normalizeLayout(next));
});

test('resolved fader design roundtrips without changing gain role or gesture style',()=>{
 const library=JSON.parse(readFileSync(new URL('layouts/mr-track-header-fader-skins.json',root),'utf8'));
 assert.equal(library.presets.length,3);
 const next=structuredClone(base),gain=next.profiles.compact.elements.find(e=>e.id==='compact-gain');
 gain.faderVisual=normalizeFaderVisual(library.presets[2]);gain.faderVisual.thumbWidth=11;
 const result=normalizeLayout(next).profiles.compact.elements.find(e=>e.id===gain.id);
 assert.equal(result.style,gain.style);assert.deepEqual(result.faderVisual,gain.faderVisual);
 gain.faderVisual.thumbWidth=1000;assert.throws(()=>normalizeLayout(next));
 gain.faderVisual.thumbWidth=11;gain.faderVisual.fillColor='url(https://example.invalid)';assert.throws(()=>normalizeLayout(next));
});

test('new native roles cannot be repurposed as arbitrary assets',()=>{
 const next=structuredClone(base);
 next.profiles.medium.elements.find(e=>e.id==='medium-freeze').kind='asset';
 assert.throws(()=>normalizeLayout(next));
});


test('all registered Gain presets keep the native role and normalize each supported part',()=>{
 const library=JSON.parse(readFileSync(new URL('layouts/mr-track-header-fader-skins.json',root),'utf8'));
 assert.equal(library.schemaVersion,1);
 assert.equal(library.component,'arrangement.trackHeader.gain');
 assert.deepEqual(library.presets.map(p=>p.preset).sort(),['micro','precision','slide']);
 for(const preset of library.presets){
  const next=structuredClone(base);
  for(const [key,p] of Object.entries(next.profiles))p.elements.find(e=>e.id===key+'-gain').faderVisual=normalizeFaderVisual(preset);
  const clean=normalizeLayout(next);
  for(const [key,p] of Object.entries(clean.profiles)){
   const gain=p.elements.find(e=>e.id===key+'-gain');
   assert.deepEqual(gain.faderVisual,normalizeFaderVisual(preset));
   assert.equal(gain.style,base.profiles[key].elements.find(e=>e.id===gain.id).style);
  }
  assert.deepEqual(normalizeLayout(JSON.parse(JSON.stringify(clean))),clean);
 }
});
