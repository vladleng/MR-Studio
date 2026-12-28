import test from 'node:test';
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import {normalizeLayout,baselineKey,previousVariantBaseline,validAssetPath,normalizeFaderVisual,groupMode,groupRows,groupRemove,groupGeometry,exampleTracks} from './layout-model.mjs';
const root=new URL('../../assets/ui/mr-uds/',import.meta.url);
const base=JSON.parse(readFileSync(new URL('layouts/mr-track-panel-layout-v1.json',root),'utf8'));
const manifest=JSON.parse(readFileSync(new URL('manifest.json',root),'utf8'));
test('approved native geometry preserved',()=>{const result=normalizeLayout(base);for(const [key,p] of Object.entries(base.profiles)){assert.equal(result.profiles[key].height,p.height);for(const e of p.elements){const a=result.profiles[key].elements.find(x=>x.id===e.id);for(const field of ['x','y','w','h','visible'])assert.equal(a[field],e[field]);}}assert.deepEqual(normalizeLayout(result),result);});
test('baseline-specific drafts',()=>{const next=structuredClone(base);next.profiles.medium.elements[0].x++;assert.notEqual(baselineKey(base),baselineKey(next));assert.equal(baselineKey(base),baselineKey(normalizeLayout(base)));});
test('native required controls and bounds',()=>{const invalid=structuredClone(base);invalid.profiles.compact.elements.shift();assert.throws(()=>normalizeLayout(invalid));const outside=structuredClone(base);outside.profiles.medium.elements[0].x=-1;assert.throws(()=>normalizeLayout(outside));});
test('legacy decorative SVG IDs migrated without altering baseline roles',()=>{const next=structuredClone(base);next.profiles.medium.elements.push({id:'svg-old',kind:'asset',x:0,y:0,w:8,h:8,visible:true,assetId:'icons/octicons/star-16'});assert.equal(normalizeLayout(next).profiles.medium.elements.find(e=>e.id==='medium-svg-old').id,'medium-svg-old');});
test('all catalog paths and Octicons accepted',()=>{assert.equal(manifest.assets.filter(a=>validAssetPath(a.file)).length,manifest.assets.length);assert.ok(manifest.assets.some(a=>a.pack==='octicons'));assert.equal(validAssetPath('svg/../evil.svg'),false);});

test('current native roles are in every canonical profile and old v1 drafts migrate',()=>{
 for(const [key,p] of Object.entries(base.profiles)){
  for(const role of ['freeze','frozen','color'])assert.ok(p.elements.some(e=>e.id===key+'-'+role));
 }
 const legacy=structuredClone(base);
 for(const p of Object.values(legacy.profiles))p.elements=p.elements.filter(e=>!['freeze','frozen','color'].some(role=>e.id.endsWith('-'+role)));
 const restored=normalizeLayout(legacy);
 for(const [key,p] of Object.entries(legacy.profiles)){
  for(const e of p.elements)assert.deepEqual(restored.profiles[key].elements.find(x=>x.id===e.id),e);
  for(const role of ['freeze','frozen','color'])assert.ok(restored.profiles[key].elements.some(e=>e.id===key+'-'+role));
 }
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


test('typed Track Headers roundtrip independently and keep native v1 profiles',()=>{
 const next=normalizeLayout(base);
 for(const key of ['compact','medium','expanded']){
  assert.ok(next.profiles[key].elements.some(e=>e.id===key+'-gain-value'));
  for(const type of ['bus','fx']){
   const elements=next.trackTypes[type][key].elements;
   assert.ok(elements.some(e=>e.id===key+'-gain-value'));
   assert.ok(!elements.some(e=>['input','record','monitor','freeze'].some(role=>e.id===key+'-'+role)));
   assert.ok(manifest.assets.some(a=>a.id===elements.find(e=>e.id===key+'-icon').assetId));
  }
  const folder=next.trackTypes.folder[key].elements;
  assert.ok(folder.some(e=>e.id===key+'-folder-toggle'));
  assert.ok(folder.some(e=>e.id===key+'-folder-menu'));
  assert.ok(!folder.some(e=>e.id===key+'-gain-value'));
 }
 next.trackTypes.bus.medium.elements.find(e=>e.id==='medium-gain-value').visible=false;
 assert.equal(next.trackTypes.fx.medium.elements.find(e=>e.id==='medium-gain-value').visible,true);
 assert.deepEqual(normalizeLayout(JSON.parse(JSON.stringify(next))),next);
});


test('folder with Bus and instrument add native roles without changing existing designs',()=>{
 const old=previousVariantBaseline(base);
 old.trackTypes.bus.expanded.elements.find(e=>e.id==='expanded-gain-value').visible=false;
 old.trackTypes.folder.medium.elements.find(e=>e.id==='medium-folder-toggle').x=7;
 const result=normalizeLayout(old);
 assert.deepEqual(previousVariantBaseline(result),old);
 for(const key of ['compact','medium','expanded']){
  const roles=type=>new Map(result.trackTypes[type][key].elements.map(e=>[e.id.slice(key.length+1),e]));
  assert.ok(!roles('bus').has('folder-toggle'));
  assert.ok(!roles('folder').has('output'));
  for(const role of ['folder-toggle','folder-menu','gain','mute','solo'])assert.ok(roles('folder-bus').has(role));
  for(const role of ['record','monitor','input','freeze'])assert.ok(!roles('folder-bus').has(role));
  const instrument=roles('instrument');
  for(const role of ['instrument-editor','record','monitor','freeze','frozen','color','gain-value'])assert.ok(instrument.has(role));
  assert.equal(instrument.get('instrument-editor').kind,'button');
  assert.ok(manifest.assets.some(a=>a.id===instrument.get('instrument-editor').assetId));
  if(key!=='compact')assert.equal(instrument.get('input').label,'MIDI: off');
 }
 assert.ok(result.trackTypes['folder-bus'].expanded.elements.some(e=>e.id==='expanded-output'));
 assert.deepEqual(normalizeLayout(JSON.parse(JSON.stringify(result))),result);
});

test('approved v5 six variants and every reference profile are preserved',()=>{
 const result=normalizeLayout(base);
 const withoutAutomation=structuredClone(result);
 for(const profiles of [withoutAutomation.profiles,...Object.values(withoutAutomation.trackTypes)])for(const [mode,p] of Object.entries(profiles))p.elements=p.elements.filter(e=>e.id!==mode+'-automation');
 assert.deepEqual(withoutAutomation,base);
 for(const profiles of [result.profiles,...Object.entries(result.trackTypes).filter(([type])=>type!=='folder').map(([,p])=>p)])for(const [mode,p] of Object.entries(profiles)){
   const role=p.elements.find(e=>e.id===mode+'-automation');assert.ok(role);assert.equal(role.kind,'button');assert.equal(role.y,p.height-19);
 }
 assert.deepEqual(normalizeLayout(result),result);
 assert.deepEqual(Object.keys(result.trackTypes).sort(),['bus','folder','folder-bus','fx','instrument']);
 for(const profiles of [result.profiles,...Object.values(result.trackTypes)])for(const p of Object.values(profiles))for(const e of p.elements)if(e.assetId)assert.ok(manifest.assets.some(a=>a.id===e.assetId),e.assetId);
});


test('group hierarchy preserves order and collapse does not delete nested children',()=>{
 const rows=exampleTracks();
 assert.deepEqual(groupRows(rows).map(r=>r.id),['t1','t2','t3','t4','t5','t6','t7']);
 assert.equal(groupRows(rows).find(r=>r.id==='t5').depth,2);
 rows[3].collapsed=true;
 assert.deepEqual(groupRows(rows).map(r=>r.id),['t1','t2','t3','t4','t6','t7']);
 rows[0].collapsed=true;
 assert.deepEqual(groupRows(rows).map(r=>r.id),['t1','t6','t7']);
 assert.equal(groupRows(rows,true).length,7);
 assert.deepEqual(groupRemove(rows,'t4').map(r=>r.id),['t1','t2','t3','t6','t7']);
});
test('group zoom resolves all profiles without modifying the approved layout',()=>{
 const layout=normalizeLayout(base),before=JSON.stringify(layout);
 assert.deepEqual([85,86,125,126].map(groupMode),['compact','medium','medium','expanded']);
 for(const type of ['audio','instrument','bus','folder','folder-bus','fx']){
  const profiles=type==='audio'?layout.profiles:layout.trackTypes[type];
  for(const p of Object.values(profiles)){
   const g=groupGeometry(layout,type,p.height+2,0);
   assert.deepEqual(g.elements,p.elements);
  }
  for(const height of [40,85,86,125,126,360])for(const depth of [0,1,2,10]){
   const g=groupGeometry(layout,type,height,depth,12);
   assert.equal(g.height,height-2);assert.equal(g.width+g.offset,244);
   for(const e of g.elements){assert.ok(e.x>=0&&e.y>=0&&e.x+e.w<=g.width&&e.y+e.h<=g.height);}
  }
 }
 assert.equal(JSON.stringify(layout),before);
});

import {DEFAULT_THEME,DEFAULT_PALETTE,defaults,normalizeColors,moveSwatch,resolvePart,contrastInk} from './color-model.mjs';
test('browser color baseline and object palette match current native sources',()=>{
  const text=readFileSync(new URL('../../apps/studio-juce/src/ObjectPalette.h',import.meta.url),'utf8');
  assert.deepEqual(DEFAULT_PALETTE,[...text.matchAll(/\{"([^"]+)",0x([0-9a-f]{6})\}/gi)].map(m=>({name:m[1],hex:'#'+m[2].toUpperCase()})));
  const tokens=readFileSync(new URL('../../apps/studio-juce/src/DesignTokens.h',import.meta.url),'utf8');
  assert.ok(tokens.includes(DEFAULT_THEME.canvas.slice(1).toLowerCase()));
  assert.equal(DEFAULT_PALETTE.length,32);
});
test('color drafts validate, preserve exact hex and reject invalid inputs',()=>{
  const d=defaults();d.theme.channel='#ABCDEF';d.palette[8].hex='#112233';d.overrides['audio/medium/medium-mute']={active:{background:'#ABC123'}};
  assert.deepEqual(normalizeColors(d),d);
  assert.throws(()=>normalizeColors({...d,theme:{channel:'url(x)'}}));
  assert.throws(()=>normalizeColors({...d,palette:[]}));
  assert.throws(()=>normalizeColors({...d,overrides:{'__proto__/x/y':{normal:{background:'#123456'}}}}));
  assert.equal(resolvePart(d,'audio/medium/medium-mute',{kind:'button'},'mute','background','active','#123456'),'#ABC123');
  assert.equal(resolvePart(d,'audio/medium/medium-mute',{kind:'button'},'mute','background','normal','#123456'),DEFAULT_THEME.channelButton);
  assert.equal(moveSwatch(d.palette,8,1),9);assert.equal(d.palette[9].hex,'#112233');
  assert.equal(contrastInk('#FFFFFF','#FFFFFF',1),'#111720');
});

import {channelBackground,channelBackgroundRole} from './color-model.mjs';
test('bundled channel colors roundtrip for Arrange and Mixer',()=>{
  const source=JSON.parse(readFileSync(new URL('tokens/mr-design-colors-v1.json',root),'utf8'));
  const doc=normalizeColors(source);
  assert.deepEqual(doc,source);
  for(const [type,role] of Object.entries({audio:'ordinary',instrument:'ordinary',folder:'folder','folder-bus':'folder',fx:'fx',bus:'bus'}))
    assert.equal(channelBackground(doc,type),source.channelBackgrounds[role]??source.theme.channel);
});
test('channel backgrounds preserve old v1 draft and resolve both views from one role',()=>{
  const old=defaults();delete old.channelBackgrounds;old.theme.channel='#234567';
  const d=normalizeColors(old);
  for(const type of ['audio','instrument','folder','folder-bus','fx','bus'])assert.equal(channelBackground(d,type),'#234567');
  d.channelBackgrounds={folder:'#456789',fx:'#56789A',bus:'#6789AB'};
  assert.deepEqual(normalizeColors(d),d);
  assert.equal(channelBackground(d,'audio'),'#234567');
  assert.equal(channelBackground(d,'instrument'),'#234567');
  assert.equal(channelBackground(d,'folder'),'#456789');
  assert.equal(channelBackground(d,'folder-bus'),'#456789');
  assert.equal(channelBackground(d,'fx'),'#56789A');
  assert.equal(channelBackground(d,'bus'),'#6789AB');
  assert.throws(()=>channelBackground(d,'send'));
  assert.equal(channelBackgroundRole('fx'),'fx');
  delete d.channelBackgrounds.folder;assert.equal(channelBackground(d,'folder'),'#234567');
  assert.throws(()=>normalizeColors({...d,channelBackgrounds:{mixer:'#123456'}}));
  assert.throws(()=>normalizeColors({...d,channelBackgrounds:{folder:'invalid'}}));
});

test('portable layout round-trips geometry, colors, group and all referenced SVGs',async()=>{
  const {makePackage,readLayoutExport,serializePackage,iconImageUrl,requiredIcons}=await import('./layout-package.mjs');
  const {defaults}=await import('./color-model.mjs');
  const colors=defaults();colors.theme.channel='#123456';colors.palette[8].hex='#ABCDEF';
  colors.channelBackgrounds.folder='#456789';
  colors.overrides['audio/medium/medium-mute']={active:{background:'#AABBCC'}};
  const group={active:true,height:148,indent:19,selected:'t4',
    tracks:exampleTracks().map(t=>t.id==='t4'?{...t,collapsed:true}:t)};
  const catalog=new Map(manifest.assets.map(a=>[a.id,a.file]));
  const read=id=>readFileSync(new URL(catalog.get(id),root),'utf8');
  const value=await makePackage({layout:base,colors,group},read);
  const loaded=readLayoutExport(serializePackage(value));
  assert.deepEqual(loaded,value);
  assert.deepEqual(loaded.layout,normalizeLayout(base));
  assert.deepEqual(loaded.icons.map(i=>i.id),requiredIcons(loaded.layout));
  assert(loaded.icons.every(i=>i.svg===read(i.id)&&iconImageUrl(i.svg).startsWith('data:image/svg+xml;')));
  assert.equal(loaded.colors.overrides['audio/medium/medium-mute'].active.background,'#AABBCC');
  assert.equal(loaded.group.tracks[3].collapsed,true);
  assert.deepEqual(readLayoutExport(JSON.stringify(base)),{layout:normalizeLayout(base)});
  const bad=structuredClone(value);bad.icons.pop();
  assert.throws(()=>readLayoutExport(JSON.stringify(bad)),/SVG/);
  const badTree=structuredClone(value);badTree.group.tracks[0].parent='t4';
  assert.throws(()=>readLayoutExport(JSON.stringify(badTree)),/вложенность/);
  assert.throws(()=>readLayoutExport(JSON.stringify(value),9*1024*1024),/8 МБ/);
  await assert.rejects(makePackage({layout:base,colors,group},()=>Promise.reject(Error('SVG unavailable'))),/SVG unavailable/);
});
