// MR Design Lab v1 — standalone static browser editor. No JUCE or DSP coupling.
// The MR UDS catalog stays canonical; portable exports include only referenced icons.
const ROOT = new URL('../../assets/ui/mr-uds/', import.meta.url);
import {normalizeLayout,baselineKey,oldEditorBaseline,previousVariantBaseline,validAssetPath,minElementWidth,normalizeFaderVisual,FADER_NUMBERS,FADER_COLORS,groupMode,isGroupFolder,exampleTracks,groupRows,groupRemove,groupGeometry} from './layout-model.mjs';
import {DEFAULT_THEME,DEFAULT_PALETTE,HEX,defaults,normalizeColors,moveSwatch,contrastInk,partsFor,inherited,resolvePart,channelBackground,channelBackgroundRole} from './color-model.mjs';
import {MAX_PACKAGE_BYTES, normalizeGroup, makePackage, readLayoutExport, serializePackage, iconImageUrl} from './layout-package.mjs';
const COLOR_STORE='mr-design-lab.colors.v1';
let colorDoc=defaults(),paletteIndex=8,appearanceState='normal';
try {
  const response=await fetch(new URL('tokens/mr-design-colors-v1.json',ROOT),{cache:'no-cache'});
  if(!response.ok)throw Error('HTTP '+response.status);
  colorDoc=normalizeColors(await response.json());
} catch(error){console.warn('Bundled colors unavailable',error);}
try{const saved=localStorage.getItem(COLOR_STORE);if(saved)colorDoc=normalizeColors(JSON.parse(saved));}catch(e){console.warn('Color draft ignored',e);}
const LEGACY_STORE = 'mr-design-lab.track-panel.v1';
const MODES = ['compact', 'medium', 'expanded'];
// Layout units are Strip logical pixels; Arrangement track height is Strip height + 2.
const HEIGHT_LIMITS = {compact:[38,83],medium:[84,123],expanded:[124,358]};
const MODE_LABELS = {compact:'COMPACT',medium:'MEDIUM',expanded:'EXPANDED'};
const TYPES = new Set(['label','button','badge','fader','meter','asset']);
const $ = (id) => document.getElementById(id);
const stage = $('track-stage');
const canvas = document.querySelector('.canvas-surface');
const stageWrap = document.querySelector('.stage-wrap');
const stageFrame = $('stage-frame');
const properties = $('properties-form');
// No handwritten baseline: the same approved JSON is bundled by the native app.
let baseline, baselineSource, STORE;
let faderPresets=[], lastSavedDesign=null;
try {
  const response=await fetch(new URL('layouts/mr-track-panel-layout-v1.json',ROOT),{cache:'no-cache'});
  if(!response.ok)throw Error('HTTP '+response.status);
  const source=await response.json();
  baselineSource=JSON.stringify(source);baseline=normalizeLayout(source);
  const presetResponse=await fetch(new URL('layouts/mr-track-header-fader-skins.json',ROOT),{cache:'no-cache'});
  if(!presetResponse.ok)throw Error('Fader presets HTTP '+presetResponse.status);
  const presetDoc=await presetResponse.json();
  if(presetDoc.schemaVersion!==1||presetDoc.component!=='arrangement.trackHeader.gain'||!Array.isArray(presetDoc.presets))throw Error('Неверная библиотека фейдеров');
  faderPresets=presetDoc.presets.map(normalizeFaderVisual);
  if(faderPresets.length!==3||new Set(faderPresets.map(v=>v.preset)).size!==3)throw Error('Неполная библиотека фейдеров');
  STORE=baselineKey(baseline);
  $('baseline-status').textContent='Baseline: approved Track Header JSON · 244 px';
} catch(error) {
  $('baseline-status').textContent='Baseline недоступен: '+error.message;
  $('save-status').textContent='Редактор заблокирован';
  document.querySelector('.workspace').inert=true;
  $('import-btn').disabled=true;$('export-btn').disabled=true;$('save-design-btn').disabled=true;
  throw error;
}
const initial=()=>deepCopy(baseline);
let embeddedIcons=new Map(),catalogAssets=[],savedGroup=null;
let doc=loadDraft();
let mode = 'medium';
let trackType = 'audio';
let chosen = null;
let assetMap = new Map();
let assetList = [];
let category = 'all';
let libraryLimit = 300;
let saveTimer = null;
let toastTimer = null;
let activePointer = null;
let groupPreview=false, groupTracks=exampleTracks(), groupSelected='t1', groupNextId=8;
const groupViewport=$('group-viewport'), groupStack=$('group-stack');
const trackLabels={audio:'Audio',instrument:'Instrument',bus:'Bus',folder:'Folder','folder-bus':'Folder + Bus',fx:'FX'};

function modeOf(panelHeight){return panelHeight<HEIGHT_LIMITS.medium[0]?'compact':panelHeight<HEIGHT_LIMITS.expanded[0]?'medium':'expanded';}
function profiles(layout){return trackType==='audio'?layout.profiles:layout.trackTypes[trackType];}
function profile(){return profiles(doc)[mode];}
function elements(){return profile().elements;}
function selected(){return elements().find(el=>el.id===chosen)||null;}
function clamp(v,a,b){return Math.max(a,Math.min(b,v));}
function snap(v){return $('snap-toggle').checked?Math.round(v/4)*4:Math.round(v);}
function safeNumber(v,def=0){const n=Number(v);return Number.isFinite(n)?n:def;}
function assetUrl(id){
  const embedded=embeddedIcons.get(id);
  if(embedded!==undefined)return iconImageUrl(embedded);
  const found=assetMap.get(id);
  if(!found||!validAssetPath(found.file))return null;
  return new URL(found.file,ROOT).href;
}
function deepCopy(v){return JSON.parse(JSON.stringify(v));}
function validateImport(value){return normalizeLayout(value);}
function loadDraft(){
  try{
    const saved=localStorage.getItem(STORE);
    if(!saved){
      for(const [options,previousBase] of [
        [{previousVariants:true},previousVariantBaseline],
        [{previousEditor:true},oldEditorBaseline]
      ]){
        const previous=localStorage.getItem(baselineKey(baseline,options));
        if(!previous)continue;
        const record=JSON.parse(previous);
        if(record.baseline===JSON.stringify(previousBase(baseline)))return validateImport(record.layout);
      }
      return initial();
    }
    const record=JSON.parse(saved);
    if(record.baseline!==JSON.stringify(baseline))return initial();
    const layout=validateImport(record.layout);
    if(Array.isArray(record.icons))
      embeddedIcons=new Map(record.icons.filter(icon=>icon&&typeof icon.id==='string'&&typeof icon.svg==='string').map(icon=>[icon.id,icon.svg]));
    if(record.group)try{savedGroup=normalizeGroup(record.group);}catch(error){console.warn('Group draft ignored',error);}
    return layout;
  }catch(error){console.warn('Draft ignored:',error);return initial();}
}
function refreshRecovery(){
  const select=$('old-drafts'),button=$('recover-draft');
  try{
    const keys=Array.from({length:localStorage.length},(_,i)=>localStorage.key(i)).filter(k=>k!==STORE&&(k===LEGACY_STORE||k?.startsWith('mr-design-lab.track-panel.v2.')));
    select.replaceChildren();
    for(const key of keys){const opt=document.createElement('option');opt.value=key;opt.textContent=key===LEGACY_STORE?'Прежний черновик v1':key.split('.').pop();select.append(opt);}
    select.hidden=button.hidden=!keys.length;
  }catch(error){console.warn('Draft recovery unavailable',error);}
}
$('recover-draft').addEventListener('click',()=>{
  try{
    const key=$('old-drafts').value;
    if(!key||!confirm('Загрузить прежний черновик вместо текущего? Сначала экспортируй текущий макет.'))return;
    const saved=JSON.parse(localStorage.getItem(key));
    doc=validateImport(key===LEGACY_STORE?saved:saved.layout);
    chosen=null;queueSave();setMode('medium');toast('Прежний черновик загружен');
  }catch(error){toast('Черновик сохранён, но не загружен: '+error.message);}
});
function queueSave(){
  $('save-status').textContent='Есть изменения';
  clearTimeout(saveTimer);
  saveTimer=setTimeout(()=>{
    try{localStorage.setItem(STORE,JSON.stringify({baseline:JSON.stringify(baseline),layout:doc,icons:[...embeddedIcons].map(([id,svg])=>({id,svg})),group:currentGroup()}));$('save-status').textContent='Сохранено в браузере';}
    catch(error){$('save-status').textContent='Экспортируй JSON';console.warn(error);}
  },250);
}
function toast(message){
  clearTimeout(toastTimer);$('toast').textContent=message;$('toast').classList.add('visible');
  toastTimer=setTimeout(()=>$('toast').classList.remove('visible'),2600);
}
async function loadAssets(){
  try{
    const [manifestResponse,tokenResponse]=await Promise.all([
      fetch(new URL('manifest.json',ROOT),{cache:'no-cache'}),
      fetch(new URL('tokens/mr-plugin-colors.json',ROOT),{cache:'no-cache'})
    ]);
    if(!manifestResponse.ok)throw Error('HTTP '+manifestResponse.status);
    const manifest=await manifestResponse.json();
    if(!Array.isArray(manifest.assets))throw Error('В manifest нет массива assets');
    catalogAssets=manifest.assets.filter(a=>a && typeof a.id==='string' && validAssetPath(a.file));
    rebuildAssetList();
    $('asset-source').textContent='Подключено: assets/ui/mr-uds';
    $('asset-count').textContent=String(assetList.length);
    if(tokenResponse.ok){
      const token=await tokenResponse.json();
      if(/^#[0-9a-f]{6}$/i.test(token.colors?.accent||''))document.documentElement.style.setProperty('--accent',token.colors.accent);
    }
    renderLibrary();renderAssetSelect();renderStage();
  }catch(err){
    $('asset-source').textContent='Каталог недоступен';
    rebuildAssetList();
    if(embeddedIcons.size){renderLibrary();renderAssetSelect();renderStage();}
    else $('asset-grid').replaceChildren(messageNode('Не удалось прочитать MR UDS. Для предпросмотра откройте проект через HTTP или GitHub Pages; file:// блокирует fetch. '+err.message));
  }
}
function rebuildAssetList(){
  assetMap=new Map(catalogAssets.map(asset=>[asset.id,asset]));
  for(const id of embeddedIcons.keys())if(!assetMap.has(id))assetMap.set(id,{id,file:''});
  assetList=[...assetMap.values()];
  $('asset-count').textContent=String(assetList.length);
}
function messageNode(message){const box=document.createElement('div');box.className='empty-library';box.textContent=message;return box;}
function setCategory(next){
  category=next;libraryLimit=300;
  document.querySelectorAll('[data-category]').forEach(v=>v.classList.toggle('selected',v.dataset.category===next));
  renderLibrary();
}
function selectRole(el){
  chosen=el.id;
  if(el.kind==='fader'&&category!=='faders'){ $('asset-search').value='';setCategory('faders');}
  else if(el.kind!=='fader'&&category==='faders')setCategory('all');
}
function paintFaderVisual(node,visual,compact=false){
  node.classList.add('resolved-fader');
  const rail=document.createElement('span');rail.className='resolved-rail';
  const fill=document.createElement('span');fill.className='resolved-fill';
  const thumb=document.createElement('span');thumb.className='resolved-thumb';
  const unity=document.createElement('span');unity.className='resolved-unity';unity.hidden=!visual.scaleVisible;
  node.style.setProperty('--fader-inset',compact?'12px':'17px');
  node.style.setProperty('--track-height',visual.trackHeight+'px');node.style.setProperty('--fill-height',visual.fillHeight+'px');
  node.style.setProperty('--thumb-width',visual.thumbWidth+'px');node.style.setProperty('--thumb-height',visual.thumbHeight+'px');
  node.style.setProperty('--fader-radius',visual.radius+'px');
  for(const k of FADER_COLORS)node.style.setProperty('--'+k,visual[k]);
  node.append(rail,fill,unity,thumb);
}
function chooseSkin(preset){
  const el=selected();
  if(!el||el.id!==mode+'-gain'||el.kind!=='fader'){toast('Сначала выбери Gain в Track Header');return;}
  if(preset==='native')delete el.faderVisual;
  else{
    const found=faderPresets.find(v=>v.preset===preset);
    if(!found)return;
    el.faderVisual=deepCopy(found);
  }
  queueSave();renderStage();renderProperties();renderLibrary();
}
function renderLibrary(){
  if(category==='faders'){
    const grid=$('asset-grid');grid.replaceChildren();
    for(const visual of faderPresets){
      const b=document.createElement('button');b.type='button';b.className='asset-card fader-card';
      b.dataset.preset=visual.preset;b.setAttribute('aria-pressed',String(selected()?.faderVisual?.preset===visual.preset));
      const preview=document.createElement('span');preview.className='skin-preview';paintFaderVisual(preview,visual);
      const label=document.createElement('small');label.textContent='MR '+visual.preset;
      b.append(preview,label);b.addEventListener('click',()=>chooseSkin(visual.preset));grid.append(b);
    }
    return;
  }
  const q=$('asset-search').value.trim().toLowerCase();
  const matches=assetList.filter(a=>(category==='all'||(category==='octicons'?a.pack==='octicons':a.pack!=='octicons'&&a.id.startsWith(category+'/'))) && (a.id.toLowerCase().includes(q)||a.file.toLowerCase().includes(q)));
  const grid=$('asset-grid');
  const frag=document.createDocumentFragment();
  for(const a of matches.slice(0,libraryLimit)){
    const b=document.createElement('button');b.type='button';b.className='asset-card';b.draggable=true;b.title=a.id;b.setAttribute('aria-label','Добавить или назначить '+a.id);
    const img=document.createElement('img');img.src=assetUrl(a.id);img.alt='';img.loading='lazy';
    const small=document.createElement('small');small.textContent=a.id.split('/').pop();b.append(img,small);
    b.addEventListener('click',()=>useAsset(a.id));
    b.addEventListener('dragstart',event=>{event.dataTransfer.setData('application/x-mruds-id',a.id);event.dataTransfer.effectAllowed='copy';});
    frag.append(b);
  }
  if(matches.length>libraryLimit){
    const more=document.createElement('button');more.type='button';more.className='button secondary';more.textContent='Ещё '+Math.min(300,matches.length-libraryLimit)+' · '+libraryLimit+' / '+matches.length;more.addEventListener('click',()=>{libraryLimit+=300;renderLibrary();});frag.append(more);
  }
  grid.replaceChildren(frag);
  if(!matches.length)grid.replaceChildren(messageNode('Не найдено. Измени поисковый запрос.'));
}
function renderAssetSelect(){
  const select=$('prop-asset');select.replaceChildren();
  const empty=document.createElement('option');empty.value='';empty.textContent='Без SVG';select.append(empty);
  const frag=document.createDocumentFragment();
  for(const a of assetList){
    const opt=document.createElement('option');opt.value=a.id;opt.textContent=a.id;frag.append(opt);
  }
  select.append(frag);
}
function useAsset(id,x=null,y=null){
  if(!assetMap.has(id))return;
  const current=selected();
  if(current?.kind==='fader'){toast('Для Gain выбери совместимый Fader skin');return;}
  if(current?.kind==='asset'){
    current.assetId=id;queueSave();renderStage();renderProperties();toast('SVG назначен: '+id);return;
  }
  const size=id.startsWith('icons/')?24:44;
  const nx=x===null?Math.round((doc.width-size)/2):x;
  const ny=y===null?Math.round((profile().height-size)/2):y;
  const el={id:mode+'-svg-'+Date.now().toString(36)+'-'+Math.random().toString(36).slice(2,5),kind:'asset',x:clamp(snap(nx),0,244-size),y:clamp(snap(ny),0,profile().height-Math.min(size,profile().height)),w:size,h:Math.min(size,profile().height),label:id.split('/').pop(),assetId:id,visible:true};
  elements().push(el);chosen=el.id;queueSave();renderStage();renderProperties();toast('SVG добавлен в '+MODE_LABELS[mode]);
}
function renderLayers(){
  const list=$('layer-list');
  const frag=document.createDocumentFragment();
  for(const el of elements()){
    const row=document.createElement('div');
    row.className='layer-row'+(el.id===chosen?' selected':'')+(el.visible?'':' is-hidden');
    const pick=document.createElement('button');
    pick.type='button';pick.className='layer-select';pick.title=el.id;
    pick.setAttribute('aria-pressed',String(el.id===chosen));
    const name=document.createElement('strong');name.textContent=el.label||el.id;
    const detail=document.createElement('small');detail.textContent=el.kind+(el.visible?'':' · скрыт');
    pick.append(name,detail);
    pick.addEventListener('click',()=>{selectRole(el);renderStage();renderProperties();});
    const visibility=document.createElement('button');
    visibility.type='button';visibility.className='layer-visibility';
    visibility.textContent=el.visible?'◉':'○';
    visibility.title=el.visible?'Скрыть слой':'Показать слой';
    visibility.setAttribute('aria-label',(el.visible?'Скрыть ':'Показать ')+(el.label||el.id));
    visibility.setAttribute('aria-pressed',String(el.visible));
    visibility.addEventListener('click',()=>{
      el.visible=!el.visible;selectRole(el);queueSave();renderStage();renderProperties();
    });
    row.append(pick,visibility);frag.append(row);
  }
  list.replaceChildren(frag);
  $('layer-count').textContent=String(elements().length);
}
function paintTrackElement(node,el,previewState,isSelected=false,type=trackType,profileMode=mode,objectColor=selectedObjectColor()){
    if(node.dataset.role==='freeze'){
      const url=assetUrl('icons/octicons/north-star-16');
      if(url){const img=document.createElement('img');img.src=url;img.alt='';img.draggable=false;node.append(img);}else node.textContent='✳';
      node.dataset.state=previewState;
    }else if(node.dataset.role==='frozen'){
      if(previewState==='frozen'||isSelected){
        const ns='http://www.w3.org/2000/svg',svg=document.createElementNS(ns,'svg');svg.setAttribute('viewBox','0 0 12 12');
        for(let i=0;i<3;i++){const a=i*Math.PI/3,line=document.createElementNS(ns,'line');for(const [k,v] of Object.entries({x1:6-5.5*Math.cos(a),y1:6-5.5*Math.sin(a),x2:6+5.5*Math.cos(a),y2:6+5.5*Math.sin(a)}))line.setAttribute(k,String(v));svg.append(line);}
        node.append(svg);
      }else node.hidden=true;
    }else if(node.dataset.role==='color'){
      node.title='Track color (пример цвета проекта)';
    }else if(el.kind==='fader'&&el.faderVisual){
      paintFaderVisual(node,el.faderVisual,el.style==='micro');
    }else if(el.kind==='fader'){
      node.dataset.style=el.style||'slide';
      const rail=document.createElement('div');rail.className='fader-rail';
      const fill=document.createElement('div');fill.className='fader-fill';
      const thumb=document.createElement('div');thumb.className='fader-thumb';
      rail.append(fill,thumb);node.append(rail);
    }else if(el.kind==='meter'){
      const line1=document.createElement('span');line1.className='meter-line';
      const line2=document.createElement('span');line2.className='meter-line';line2.style.opacity='.55';
      node.append(line1,line2);
    }else if(el.kind==='asset'||node.dataset.role==='instrument-editor'||node.dataset.role==='automation'){
      const url=assetUrl(el.assetId);
      if(url){const img=document.createElement('img');img.src=url;img.alt=el.label||'SVG';img.draggable=false;node.append(img);}
      else{node.textContent='◇';node.title='SVG появится после загрузки каталога';}
    }else node.textContent=el.label;
    applyElementColors(node,el,type,profileMode,objectColor);
 }
function renderStage(){
  const p=profile();
  stage.style.height=p.height+'px';
  stage.style.width=doc.width+'px';
  $('stage-size').textContent=doc.width+' × '+p.height;
  $('stage-height-caption').textContent='↕ '+p.height+' px';
  $('canvas-mode-label').textContent=$('track-type').selectedOptions[0].textContent+' / '+MODE_LABELS[mode];
  stage.dataset.trackType=trackType;
  applyChannelBackground(stage,trackType);
  stage.dataset.previewState=$('preview-state').value;
  const frag=document.createDocumentFragment();
  for(const el of p.elements){
    if(!el.visible)continue;
    const node=document.createElement('div');
    node.className='track-element kind-'+el.kind;node.dataset.id=el.id;node.dataset.role=el.id.slice(mode.length+1);node.tabIndex=0;
    node.setAttribute('role','button');node.setAttribute('aria-label',el.label||el.kind);node.setAttribute('aria-selected',String(el.id===chosen));
    node.style.cssText='left:'+el.x+'px;top:'+el.y+'px;width:'+el.w+'px;height:'+el.h+'px;';
    paintTrackElement(node,el,$('preview-state').value,el.id===chosen);
    node.addEventListener('pointerdown',event=>beginPointer(event,node,el));
    node.addEventListener('keydown',event=>elementKey(event,el));
    frag.append(node);
  }
  stage.replaceChildren(frag);
  $('selected-counter').textContent=selected()?'Выбран: '+(selected().label||selected().kind):'Нет выделения';
  renderLayers();
  if(groupPreview)renderGroup();
}
function beginPointer(event,node,el){
  if(event.button!==0)return;
  event.preventDefault();
  selectRole(el);
  renderProperties();
  stage.querySelectorAll('.track-element').forEach(n=>n.setAttribute('aria-selected',String(n.dataset.id===chosen)));
  const bounds=node.getBoundingClientRect();
  const isResize=event.clientX>bounds.right-13 && event.clientY>bounds.bottom-13 && el.id===chosen;
  const stageBounds=stage.getBoundingClientRect();
  activePointer={el,node,x:event.clientX,y:event.clientY,start:{x:el.x,y:el.y,w:el.w,h:el.h},resize:isResize,ratio:doc.width/stageBounds.width};
  node.setPointerCapture(event.pointerId);
}
stage.addEventListener('pointermove',event=>{
  if(!activePointer||event.buttons===0)return;
  const {el,node,x,y,start,resize,ratio}=activePointer;
  const dx=(event.clientX-x)*ratio,dy=(event.clientY-y)*ratio;
  if(resize){
    el.w=clamp(snap(start.w+dx),minElementWidth(el),doc.width-start.x);
    el.h=clamp(snap(start.h+dy),8,profile().height-start.y);
    node.style.width=el.w+'px';node.style.height=el.h+'px';
  }else{
    el.x=clamp(snap(start.x+dx),0,doc.width-el.w);
    el.y=clamp(snap(start.y+dy),0,profile().height-el.h);
    node.style.left=el.x+'px';node.style.top=el.y+'px';
  }
  renderProperties();queueSave();
});
function endPointer(){if(activePointer){activePointer=null;renderStage();}}
stage.addEventListener('pointerup',endPointer);
stage.addEventListener('pointercancel',endPointer);
stage.addEventListener('dragover',event=>{if(event.dataTransfer.types.includes('application/x-mruds-id')){event.preventDefault();event.dataTransfer.dropEffect='copy';stage.classList.add('drag-over');}});
stage.addEventListener('dragleave',()=>stage.classList.remove('drag-over'));
stage.addEventListener('drop',event=>{
  stage.classList.remove('drag-over');
  const id=event.dataTransfer.getData('application/x-mruds-id');
  if(!assetMap.has(id))return;
  event.preventDefault();
  const r=stage.getBoundingClientRect(),ratio=doc.width/r.width;
  useAsset(id,(event.clientX-r.left)*ratio,(event.clientY-r.top)*ratio);
});
stage.addEventListener('pointerdown',event=>{if(event.target===stage){chosen=null;renderStage();renderProperties();}});
function elementKey(event,el){
  if(event.key==='Delete'||event.key==='Backspace'){
    if(el.kind==='asset'&&el.id!==mode+'-icon'){event.preventDefault();elements().splice(elements().indexOf(el),1);chosen=null;queueSave();renderStage();renderProperties();}
    return;
  }
  const dir={ArrowLeft:[-1,0],ArrowRight:[1,0],ArrowUp:[0,-1],ArrowDown:[0,1]}[event.key];
  if(!dir)return;
  event.preventDefault();const step=event.shiftKey?4:1;
  el.x=clamp(el.x+dir[0]*step,0,244-el.w);el.y=clamp(el.y+dir[1]*step,0,profile().height-el.h);
  chosen=el.id;queueSave();renderStage();renderProperties();
  stage.querySelector('[data-id="'+CSS.escape(el.id)+'"]')?.focus();
}
function renderProperties(){
  const el=selected();
  properties.hidden=!el;$('empty-properties').hidden=Boolean(el);
  if(!el)return;
  $('selection-title').textContent=el.label||el.id;
  $('selection-type').textContent=el.kind.toUpperCase()+' · '+MODE_LABELS[mode];
  for(const prop of ['x','y','w','h'])$('prop-'+prop).value=el[prop];
  $('prop-w').min=String(minElementWidth(el));
  $('prop-label').value=el.label||'';
  $('prop-visible').checked=el.visible;
  $('prop-style').value=el.faderVisual?.preset||'native';
  $('fader-parts').hidden=!el.faderVisual;
  if(el.faderVisual){for(const k of [...Object.keys(FADER_NUMBERS),...FADER_COLORS])$('skin-'+k).value=el.faderVisual[k];$('skin-scaleVisible').checked=el.faderVisual.scaleVisible;}
  $('prop-asset').value=assetMap.has(el.assetId)?el.assetId:'';
  $('prop-style').parentElement.hidden=el.id!==mode+'-gain'||el.kind!=='fader';
  $('prop-asset').parentElement.hidden=el.kind!=='asset'&&el.id!==mode+'-instrument-editor';
  renderAppearance();
  $('delete-btn').disabled=el.kind!=='asset'||el.id===mode+'-icon';
  $('duplicate-btn').disabled=el.kind!=='asset';
}
function updateElement(prop,value){
  const el=selected();if(!el)return;
  if(['x','y','w','h'].includes(prop)){
    const n=Math.round(safeNumber(value,el[prop]));
    if(prop==='x')el.x=clamp(n,0,doc.width-el.w);
    if(prop==='y')el.y=clamp(n,0,profile().height-el.h);
    if(prop==='w'){el.w=clamp(n,minElementWidth(el),doc.width-el.x);}
    if(prop==='h'){el.h=clamp(n,8,profile().height-el.y);}
  }else if(prop==='visible')el.visible=Boolean(value);
  else if(prop==='label')el.label=String(value).slice(0,80);
  else if(prop==='assetId'&&assetMap.has(value))el.assetId=value;
  queueSave();renderStage();renderProperties();
}
for(const key of ['x','y','w','h'])$('prop-'+key).addEventListener('change',event=>updateElement(key,event.target.value));
$('prop-label').addEventListener('change',event=>updateElement('label',event.target.value));
$('prop-visible').addEventListener('change',event=>updateElement('visible',event.target.checked));
$('prop-style').addEventListener('change',event=>chooseSkin(event.target.value));
for(const [k,[lo,hi]] of Object.entries(FADER_NUMBERS))$('skin-'+k).addEventListener('change',event=>{
  const el=selected();if(!el?.faderVisual)return;
  el.faderVisual[k]=clamp(Math.round(safeNumber(event.target.value,el.faderVisual[k])),lo,hi);queueSave();renderStage();renderProperties();
});
for(const k of FADER_COLORS)$('skin-'+k).addEventListener('input',event=>{
  const el=selected();if(!el?.faderVisual||!/^#[0-9a-f]{6}$/i.test(event.target.value))return;
  el.faderVisual[k]=event.target.value;queueSave();renderStage();
});
$('skin-scaleVisible').addEventListener('change',event=>{const el=selected();if(!el?.faderVisual)return;el.faderVisual.scaleVisible=event.target.checked;queueSave();renderStage();});
$('prop-asset').addEventListener('change',event=>updateElement('assetId',event.target.value));
$('duplicate-btn').addEventListener('click',()=>{
  const el=selected();if(!el||el.kind!=='asset')return;
  const copy=deepCopy(el);copy.id=mode+'-svg-'+Date.now().toString(36);copy.x=clamp(el.x+8,0,244-el.w);copy.y=clamp(el.y+8,0,profile().height-el.h);
  elements().push(copy);chosen=copy.id;queueSave();renderStage();renderProperties();
});
$('delete-btn').addEventListener('click',()=>{
  const el=selected();if(!el||el.kind!=='asset'||el.id===mode+'-icon')return;elements().splice(elements().indexOf(el),1);chosen=null;queueSave();renderStage();renderProperties();
});
function setMode(key){
  if(!MODES.includes(key))return;
  mode=key;chosen=null;activePointer=null;
  document.querySelectorAll('[data-mode]').forEach(b=>b.setAttribute('aria-selected',String(b.dataset.mode===mode)));
  $('track-height').value=profile().height+2;
  $('track-height-label').textContent=String(profile().height+2)+' px';
  renderStage();renderProperties();applyFit();
}
function groupTarget(){
  return groupTracks.find(t=>t.id===groupSelected);
}
function selectGroupTrack(id){
  groupSelected=id;
  const row=groupTarget();
  renderGroup(isGroupFolder(row?.type)?row.id:row?.parent??'');queueSave();
}
function renderGroup(parentChoice=$('group-parent').value){
  if(!groupPreview)return;
  const height=Number($('group-height').value),indent=Number($('group-indent').value);
  const rows=groupRows(groupTracks),all=groupRows(groupTracks,true);
  $('group-height-label').textContent=height+' px';$('group-indent-label').textContent=indent+' px';
  $('group-profile-label').textContent=MODE_LABELS[groupMode(height)];
  document.querySelectorAll('[data-group-height]').forEach(b=>b.setAttribute('aria-pressed',String(Number(b.dataset.groupHeight)===height)));
  const parent=$('group-parent');parent.replaceChildren(new Option('Корень проекта',''));
  for(const row of all)if(isGroupFolder(row.type))parent.add(new Option('　'.repeat(row.depth)+row.name,row.id));
  parent.value=Array.from(parent.options).some(o=>o.value===parentChoice)?parentChoice:'';
  const fragment=document.createDocumentFragment();
  for(const row of rows){
    const geometry=groupGeometry(doc,row.type,height,row.depth,indent);
    const line=document.createElement('div');line.className='group-row';line.dataset.trackId=row.id;line.dataset.depth=row.depth;
    line.style.height=height+'px';line.style.paddingLeft=geometry.offset+'px';
    line.setAttribute('aria-label',row.name+' · '+trackLabels[row.type]);
    line.dataset.selected=String(row.id===groupSelected);
    const panel=document.createElement('div');panel.className='track-stage group-track-stage';panel.dataset.trackType=row.type;applyChannelBackground(panel,row.type);
    panel.style.width=geometry.width+'px';panel.style.height=geometry.height+'px';
    panel.addEventListener('click',()=>selectGroupTrack(row.id));
    panel.tabIndex=0;panel.addEventListener('keydown',e=>{if(e.target===panel&&(e.key==='Enter'||e.key===' ')){e.preventDefault();selectGroupTrack(row.id);}});
    for(const el of geometry.elements){
      if(!el.visible)continue;
      const role=el.id.slice(geometry.mode.length+1);
      const toggle=role==='folder-toggle'&&isGroupFolder(row.type);
      const node=document.createElement(toggle?'button':'div');
      node.className='track-element kind-'+el.kind;node.dataset.role=role;
      node.style.cssText='left:'+el.x+'px;top:'+el.y+'px;width:'+el.w+'px;height:'+el.h+'px;';
      paintTrackElement(node,el,'normal',false,row.type,geometry.mode,groupObjectColor(row));
      if(role==='name'){node.textContent=row.name;node.title=row.name;}
      if(toggle){
        node.type='button';node.textContent=row.collapsed?'▸':'▾';
        node.setAttribute('aria-expanded',String(!row.collapsed));node.setAttribute('aria-label',(row.collapsed?'Раскрыть ':'Свернуть ')+row.name);
        node.addEventListener('click',e=>{e.stopPropagation();const target=groupTracks.find(t=>t.id===row.id);target.collapsed=!target.collapsed;groupSelected=row.id;renderGroup(row.id);queueSave();});
      }
      panel.append(node);
    }
    line.append(panel);fragment.append(line);
  }
  groupStack.replaceChildren(fragment);
  $('group-count').textContent=rows.length+' / '+groupTracks.length+' треков';
  $('group-edit').disabled=!groupTarget();$('group-remove').disabled=!groupTarget();
  $('group-add').disabled=groupTracks.length>=64;
}
function currentGroup(){
  return {active:groupPreview,tracks:groupTracks,selected:groupSelected,height:Number($('group-height').value),indent:Number($('group-indent').value)};
}
function restoreGroup(group){
  groupTracks=group.tracks;groupSelected=group.selected;
  groupNextId=1+Math.max(0,...groupTracks.map(track=>Number(track.id.slice(1))));
  $('group-height').value=group.height;$('group-indent').value=group.indent;
  setPreview(group.active?'group':'single');
}
function setPreview(next){
  groupPreview=next==='group';
  $('preview-single').setAttribute('aria-pressed',String(!groupPreview));$('preview-group').setAttribute('aria-pressed',String(groupPreview));
  $('single-preview-panel').hidden=groupPreview; // visibility only; keep draft controls unchanged
  document.querySelector('.mode-switcher').hidden=groupPreview;
  $('group-preview-panel').hidden=!groupPreview;
  $('reset-btn').disabled=groupPreview;
  for(const sidebar of document.querySelectorAll('.workspace > .sidebar'))sidebar.inert=groupPreview;
  if(groupPreview)renderGroup(groupTarget()&&isGroupFolder(groupTarget().type)?groupSelected:groupTarget()?.parent??'');
  else {groupStack.replaceChildren();renderStage();renderProperties();applyFit();}
  queueSave();
}
function zoomGroup(next,anchor=null){
  const input=$('group-height'),previous=Number(input.value),height=clamp(Math.round(next),40,360);
  if(previous===height)return;
  const top=groupViewport.scrollTop;
  input.value=height;renderGroup();queueSave();
  if(anchor!==null)groupViewport.scrollTop=(top+anchor)*height/previous-anchor;
}
$('preview-single').addEventListener('click',()=>setPreview('single'));
$('preview-group').addEventListener('click',()=>setPreview('group'));
$('group-height').addEventListener('input',()=>{renderGroup();queueSave();});
$('group-indent').addEventListener('input',()=>{renderGroup();queueSave();});
document.querySelectorAll('[data-group-height]').forEach(b=>b.addEventListener('click',()=>zoomGroup(Number(b.dataset.groupHeight))));
groupViewport.addEventListener('wheel',e=>{
  if(!e.ctrlKey)return;e.preventDefault();
  zoomGroup(Number($('group-height').value)+(e.deltaY<0?12:-12),e.clientY-groupViewport.getBoundingClientRect().top);
},{passive:false});
$('group-add').addEventListener('click',()=>{
  if(groupTracks.length>=64)return;
  const type=$('group-add-type').value,parent=$('group-parent').value||null;
  const id='t'+groupNextId++;
  if(parent){let p=groupTracks.find(t=>t.id===parent);while(p){p.collapsed=false;p=groupTracks.find(t=>t.id===p.parent);}}
  const row={id,type,name:trackLabels[type]+' '+id.slice(1),parent,collapsed:false};
  groupTracks.push(row);groupSelected=id;renderGroup(isGroupFolder(type)?id:parent||'');queueSave();
  groupStack.querySelector('[data-track-id="'+id+'"]').scrollIntoView({block:'nearest'});
});
$('group-remove').addEventListener('click',()=>{
  const row=groupTarget();if(!row)return;
  groupTracks=groupRemove(groupTracks,row.id);groupSelected=row.parent||groupRows(groupTracks)[0]?.id||null;renderGroup(groupTarget()?.parent||'');queueSave();
});
$('group-edit').addEventListener('click',()=>{
  const row=groupTarget();if(!row)return;
  trackType=row.type;$('track-type').value=trackType;setPreview('single');setMode(groupMode(Number($('group-height').value)));
});
$('group-reset').addEventListener('click',()=>{
  groupTracks=exampleTracks();groupNextId=8;groupSelected='t1';$('group-height').value=112;$('group-indent').value=12;renderGroup('t1');groupViewport.scrollTop=0;queueSave();
});
function applyFit(){
  // Keep the resized stage inside the canvas via a separate flow-space frame.
  // Pointer movement remains correct because it reads the actual rendered bounds.
  const r=canvas.getBoundingClientRect();
  const height=stageWrap.offsetHeight||profile().height+65;
  const scale=clamp(Math.min(2,(r.width-70)/280,(r.height-75)/height),.6,2);
  stageWrap.style.transform='scale('+scale+')';
  stageFrame.style.width=Math.ceil(280*scale)+'px';
  stageFrame.style.height=Math.ceil(height*scale)+'px';
}
$('track-type').addEventListener('change',event=>{
  trackType=event.target.value;
  setMode(mode);
});
document.querySelectorAll('[data-mode]').forEach(b=>b.addEventListener('click',()=>setMode(b.dataset.mode)));
$('track-height').addEventListener('input',event=>{
  const panelHeight=clamp(Number(event.target.value)-2,HEIGHT_LIMITS.compact[0],HEIGHT_LIMITS.expanded[1]);
  const next=modeOf(panelHeight);
  if(next!==mode){setMode(next);}
  const previousHeight=profile().height;
  profile().height=panelHeight;
  for(const el of elements()){
    if(el.id===mode+'-color')el.h=clamp(el.h+panelHeight-previousHeight,8,panelHeight);
    else el.h=clamp(el.h,8,panelHeight);
    el.y=clamp(el.y,0,panelHeight-el.h);
  }
  $('track-height').value=panelHeight+2;
  $('track-height-label').textContent=(panelHeight+2)+' px';
  queueSave();renderStage();renderProperties();applyFit();
});
$('preview-state').addEventListener('change',renderStage);
$('appearance-state').addEventListener('change',e=>{appearanceState=e.target.value;$('appearance-edit-state').value=appearanceState;renderStage();renderAppearance();});
$('zoom-fit').addEventListener('click',applyFit);
window.addEventListener('resize',applyFit);
$('asset-search').addEventListener('input',()=>{libraryLimit=300;renderLibrary();});
document.querySelectorAll('[data-category]').forEach(b=>b.addEventListener('click',()=>{
  setCategory(b.dataset.category);
}));
$('reset-btn').addEventListener('click',()=>{
  if(!confirm('Восстановить исходный макет только для режима '+MODE_LABELS[mode]+'?'))return;
  profiles(doc)[mode]=profiles(initial())[mode];chosen=null;queueSave();setMode(mode);toast('Макет режима восстановлен');
});
$('restore-all-btn').addEventListener('click',()=>{
  if(!confirm('Восстановить исходные макеты всех типов? Сначала экспортируй JSON для резервной копии.'))return;
  doc=initial();chosen=null;queueSave();setMode('medium');toast('Исходные макеты восстановлены');
});
$('save-design-btn').addEventListener('click',async()=>{
  try{
    if(!window.showDirectoryPicker){toast('Запись файла недоступна: используй Экспорт макета');return;}
    const next=validateImport(doc), json=JSON.stringify(next,null,2)+'\n';
    const root=await window.showDirectoryPicker({id:'mr-studio-design',mode:'readwrite'});
    await root.getFileHandle('AGENTS.md');
    let dir=root;
    for(const part of ['assets','ui','mr-uds','layouts'])dir=await dir.getDirectoryHandle(part);
    const handle=await dir.getFileHandle('mr-track-panel-layout-v1.json');
    const raw=JSON.parse(await (await handle.getFile()).text());
    validateImport(raw);
    const before=JSON.stringify(raw);
    if(before!==baselineSource&&before!==lastSavedDesign){
      toast('Checkout отличается от загруженной базы. Синхронизируй или импортируй дизайн; файл не изменён.');return;
    }
    if(!confirm('Сохранить дизайн в '+root.name+'/assets/ui/mr-uds/layouts/mr-track-panel-layout-v1.json?'))return;
    // Refuse to overwrite a file changed while the confirmation was open.
    const recheck=JSON.stringify(JSON.parse(await (await handle.getFile()).text()));
    if(before!==recheck){toast('Файл изменился. Сохранение отменено.');return;}
    const writer=await handle.createWritable();await writer.write(json);await writer.close();
    lastSavedDesign=JSON.stringify(next);toast('Файл сохранён. Для релиза требуется commit/merge.');
  }catch(err){if(err.name!=='AbortError')toast('Ошибка сохранения: '+err.message);}
});
$('export-btn').addEventListener('click',async()=>{
  const button=$('export-btn');button.disabled=true;
  try{
    await catalogReady;
    const icons=new Map(embeddedIcons),assets=new Map(assetMap);
    const bundle=await makePackage({layout:doc,colors:colorDoc,group:currentGroup()},async id=>{
      if(icons.has(id))return icons.get(id);
      const asset=assets.get(id);
      if(!asset||!validAssetPath(asset.file))throw Error('SVG отсутствует в каталоге: '+id);
      const response=await fetch(new URL(asset.file,ROOT));
      if(!response.ok)throw Error('Не удалось загрузить SVG: '+id);
      return response.text();
    });
    const blob=new Blob([serializePackage(bundle)],{type:'application/json;charset=utf-8'});
    const url=URL.createObjectURL(blob);const a=document.createElement('a');a.href=url;a.download='mr-design-lab-layout-v1.json';document.body.append(a);a.click();a.remove();setTimeout(()=>URL.revokeObjectURL(url),1000);
    toast('Макет, цвета и SVG экспортированы в один JSON');
  }catch(err){toast('Ошибка экспорта: '+err.message);}
  finally{button.disabled=false;}
});
$('import-btn').addEventListener('click',()=>$('import-file').click());
$('import-file').addEventListener('change',async event=>{
  const file=event.target.files[0];event.target.value='';if(!file)return;
  try{
    if(file.size>MAX_PACKAGE_BYTES)throw Error('Файл больше 8 МБ');
    const next=readLayoutExport(await file.text(),file.size);
    doc=next.layout;chosen=null;
    embeddedIcons=new Map((next.icons??[]).map(({id,svg})=>[id,svg]));rebuildAssetList();
    if(next.colors){
      colorDoc=next.colors;paletteIndex=Math.min(8,colorDoc.palette.length-1);
      refreshColors();renderTheme();renderPalette();renderAppearance();
    }
    renderLibrary();renderAssetSelect();setMode('medium');
    if(next.group)restoreGroup(next.group);
    queueSave();toast(next.colors?'Полный макет импортирован':'Макеты Track Header импортированы');
  }catch(err){toast('Импорт не выполнен: '+err.message);}
});
// Color state is intentionally independent of the approved geometry JSON.
function selectedObjectColor(){return colorDoc.palette[Math.min(paletteIndex,colorDoc.palette.length-1)].hex;}
function groupObjectColor(row){return row.id===groupSelected?selectedObjectColor():colorDoc.palette[(Number(row.id.slice(1))+7)%colorDoc.palette.length].hex;}
function colorKey(type,profileMode,el){return type+'/'+profileMode+'/'+el.id;}
function applyChannelBackground(node,type){
  node.style.setProperty('--resolved-channel-background',channelBackground(colorDoc,type));
}
function paintChannelBackgroundSamples(){
  document.querySelectorAll('[data-channel-sample]').forEach(node=>applyChannelBackground(node,node.dataset.channelSample));
}
function themeVars(){for(const [k,v] of Object.entries(colorDoc.theme))document.documentElement.style.setProperty('--mr-'+k,v);}
function persistColors(){
  try{localStorage.setItem(COLOR_STORE,JSON.stringify(normalizeColors(colorDoc)));$('colors-status').textContent='Цвета сохранены в браузере';}
  catch(e){$('colors-status').textContent='Экспортируй цвета: '+e.message;}
}
function previewStateFor(node,role){if(role==='freeze'&&node.dataset.state==='unavailable')return 'disabled';return appearanceState;}
function applyElementColors(node,el,type,profileMode,objectColor){
  const role=node.dataset.role,key=colorKey(type,profileMode,el),state=(type==='folder'&&['gain','pan','mute','solo'].includes(role))?'disabled':(previewStateFor(node,role));
  const overrides=colorDoc.overrides[key]||{};
  node.dataset.appearanceState=state;
  for(const part of partsFor(el,role)){
    const value=resolvePart(colorDoc,key,el,role,part,state,objectColor);
    if(value)node.style.setProperty('--part-'+part,value);
    for(const st of ['hover','active','disabled']){const c=resolvePart(colorDoc,key,el,role,part,st,objectColor);if(c)node.style.setProperty('--part-'+part+'-'+st,c);}
  }
  const explicit=part=>Boolean(overrides[state]?.[part]||overrides.normal?.[part]);
  for(const part of ['background','border'])if(explicit(part)&&(!['button','badge'].includes(el.kind)||['freeze','frozen','color'].includes(role)))node.style[part==='border'?'borderColor':'backgroundColor']=resolvePart(colorDoc,key,el,role,part,state,objectColor);
  if(role==='color')node.style.backgroundColor=resolvePart(colorDoc,key,el,role,'background',state,objectColor);
  const img=node.querySelector('img');
  // SVG original is preserved unless the user explicitly chooses a monochrome tint.
  if(img&&(role==='freeze'||explicit('foreground'))){
    const mask=document.createElement('span');mask.className='color-tint';mask.style.maskImage='url("'+img.src+'")';mask.style.webkitMaskImage=mask.style.maskImage;
    img.style.opacity='0';node.append(mask);
  }
  if(role==='frozen')node.style.color=resolvePart(colorDoc,key,el,role,'foreground',state,objectColor);
}
const labels={canvas:'Canvas',window:'Window',panel:'Panel',raised:'Raised',text:'Text',muted:'Secondary text',border:'Border',separator:'Separator',focus:'Focus',on:'On',error:'Error',warning:'Warning',channel:'Track background',channelButton:'Track button',channelText:'Track text',channelSelection:'Track selection',controlRail:'Fader rail',controlFill:'Fader fill',controlThumb:'Fader thumb',controlStroke:'Fader outline',controlScale:'Fader scale',meterOff:'Meter off',meterLow:'Meter low',meterMid:'Meter mid',meterHigh:'Meter high',meterPeak:'Meter peak',muteActive:'Mute active',soloActive:'Solo active',recordActive:'Record active',monitorActive:'Monitor active',activeText:'Active text',freeze:'Freeze / Frozen'};
function hexField(parent,label,value,change,id,reset=null){
  const row=document.createElement('div');row.className='hex-row';
  const name=document.createElement('span');name.textContent=label;
  const picker=document.createElement('input');picker.type='color';picker.value=value;picker.setAttribute('aria-label',label+' picker');
  const input=document.createElement('input');input.type='text';input.value=value;input.maxLength=7;input.spellcheck=false;input.setAttribute('aria-label',label+' HEX');if(id)input.id=id;
  function update(v){if(!HEX.test(v)){input.setAttribute('aria-invalid','true');return;}input.removeAttribute('aria-invalid');const c=v.toUpperCase();picker.value=c;input.value=c;change(c);}
  picker.addEventListener('input',()=>update(picker.value));input.addEventListener('change',()=>update(input.value));
  input.addEventListener('keydown',e=>{if(e.key==='Enter'){e.preventDefault();update(input.value);}});
  row.append(name,picker,input);
  if(reset){const button=document.createElement('button');button.type='button';button.className='hex-reset';button.textContent='↺';button.title='Наследовать';button.setAttribute('aria-label','Наследовать '+label);button.addEventListener('click',reset);row.append(button);}
  parent.append(row);
}
function refreshColors(){themeVars();persistColors();renderStage();renderObjectPreview();paintChannelBackgroundSamples();syncChannelFields();}
const channelFields=[['ordinary','audio','Audio / Instrument'],['folder','folder','Folder / Folder + Bus'],['fx','fx','FX Return'],['bus','bus','Bus']];
function syncChannelFields(){
  for(const [role,type] of channelFields){
    const row=$('channel-bg-'+role)?.parentElement;if(!row)continue;
    const value=channelBackground(colorDoc,type),input=row.querySelector('input[type=text]'),picker=row.querySelector('input[type=color]');
    if(document.activeElement!==input&&!input.hasAttribute('aria-invalid'))input.value=value;
    if(document.activeElement!==picker)picker.value=value;
    row.querySelector('span').textContent=channelFields.find(v=>v[0]===role)[2]+(role!=='ordinary'&&!Object.hasOwn(colorDoc.channelBackgrounds,role)?' · inherited':'');
  }
  const ordinary=$('theme-channel');if(ordinary&&document.activeElement!==ordinary&&!ordinary.hasAttribute('aria-invalid')){ordinary.value=colorDoc.theme.channel;ordinary.parentElement.querySelector('input[type=color]').value=colorDoc.theme.channel;}
}
function renderChannelBackgrounds(){
  const target=$('channel-background-fields');target.replaceChildren();
  for(const [role,type,label] of channelFields){
    hexField(target,label,channelBackground(colorDoc,type),value=>{
      if(role==='ordinary')colorDoc.theme.channel=value;
      else colorDoc.channelBackgrounds[role]=value;
      refreshColors();
    },'channel-bg-'+role,()=>{
      if(role==='ordinary')colorDoc.theme.channel=DEFAULT_THEME.channel;
      else delete colorDoc.channelBackgrounds[role];
      refreshColors();renderChannelBackgrounds();
    });
  }
  syncChannelFields();paintChannelBackgroundSamples();
}
function renderTheme(){
  const target=$('theme-fields');target.replaceChildren();
  for(const key of Object.keys(DEFAULT_THEME))hexField(target,labels[key]||key,colorDoc.theme[key],value=>{colorDoc.theme[key]=value;refreshColors();},'theme-'+key,()=>{colorDoc.theme[key]=DEFAULT_THEME[key];refreshColors();renderTheme();});
  renderChannelBackgrounds();
}
function renderObjectPreview(){
  const c=selectedObjectColor(),kind=$('object-preview-type').value,preview=$('object-color-preview');
  applyChannelBackground($('object-color-track'),'audio');
  preview.style.setProperty('--sample-color',c);preview.style.setProperty('--sample-ink',contrastInk(c,colorDoc.theme.canvas));
  $('object-color-track').textContent=kind==='track'?'Guitar':kind==='marker'?'Marker':'Section';
  $('object-color-clip').textContent=kind==='track'?'Guitar 01 · ▂▅▃▆▂▇▃▅▂▆':kind==='marker'?'Marker 01':'Verse · 01';
}
function paintSwatchButtons(){const buttons=$('object-swatches').children;for(let i=0;i<colorDoc.palette.length;i++){const s=colorDoc.palette[i],b=buttons[i];if(!b)continue;b.style.backgroundColor=s.hex;b.style.color=contrastInk(s.hex,colorDoc.theme.canvas,1);b.title=s.name+' '+s.hex;b.setAttribute('aria-label',b.title);}}
function renderPalette(){
  paletteIndex=Math.min(paletteIndex,colorDoc.palette.length-1);
  const target=$('object-swatches');target.replaceChildren();
  colorDoc.palette.forEach((s,i)=>{const b=document.createElement('button');b.type='button';b.style.backgroundColor=s.hex;b.style.color=contrastInk(s.hex,colorDoc.theme.canvas,1);b.title=s.name+' '+s.hex;b.setAttribute('aria-label',s.name+' '+s.hex);b.setAttribute('aria-pressed',String(i===paletteIndex));b.textContent=i===paletteIndex?'✓':'';b.addEventListener('click',()=>{paletteIndex=i;renderPalette();renderStage();});target.append(b);});
  const editor=$('swatch-edit');editor.replaceChildren();
  const name=document.createElement('input');name.id='swatch-name';name.type='text';name.maxLength=40;name.value=colorDoc.palette[paletteIndex].name;name.setAttribute('aria-label','Название цвета');name.addEventListener('change',()=>{if(name.value.trim()){colorDoc.palette[paletteIndex].name=name.value.trim();persistColors();renderPalette();}});editor.append(name);
  hexField(editor,'HEX',selectedObjectColor(),v=>{colorDoc.palette[paletteIndex].hex=v;refreshColors();paintSwatchButtons();},'swatch-hex');
  $('swatch-left').disabled=paletteIndex===0;$('swatch-right').disabled=paletteIndex===colorDoc.palette.length-1;
  $('swatch-add').disabled=colorDoc.palette.length>=32;$('swatch-remove').disabled=colorDoc.palette.length<=8;
  renderObjectPreview();
}
function renderAppearance(){
  const el=selected(),target=$('appearance-fields');target.replaceChildren();if(!el)return;
  const key=colorKey(trackType,mode,el),role=el.id.slice(mode.length+1),state=$('appearance-edit-state').value;
  for(const part of partsFor(el,role)){
    const explicit=colorDoc.overrides[key]?.[state]?.[part];
    const label=(part==='foreground'&&['asset','button'].includes(el.kind)&&['icon','freeze','instrument-editor'].includes(role)?'Tint / foreground':part)+(explicit?' · custom':' · inherited');
    hexField(target,label,resolvePart(colorDoc,key,el,role,part,state,selectedObjectColor()),v=>{
      ((colorDoc.overrides[key]??={})[state]??={})[part]=v;refreshColors();
    },'appearance-'+part,()=>{const parts=colorDoc.overrides[key]?.[state];if(parts)delete parts[part];colorDoc=normalizeColors(colorDoc);refreshColors();renderAppearance();});
  }
}
$('appearance-edit-state').addEventListener('change',e=>{appearanceState=e.target.value;$('appearance-state').value=appearanceState;renderStage();renderAppearance();});
$('object-preview-type').addEventListener('change',renderObjectPreview);
for(const [id,delta] of [['swatch-left',-1],['swatch-right',1]])$(id).addEventListener('click',()=>{paletteIndex=moveSwatch(colorDoc.palette,paletteIndex,delta);refreshColors();renderPalette();});
$('swatch-add').addEventListener('click',()=>{if(colorDoc.palette.length<32){colorDoc.palette.push({name:'Custom',hex:selectedObjectColor()});paletteIndex=colorDoc.palette.length-1;refreshColors();renderPalette();}});
$('swatch-remove').addEventListener('click',()=>{if(colorDoc.palette.length>8){colorDoc.palette.splice(paletteIndex,1);paletteIndex=Math.min(paletteIndex,colorDoc.palette.length-1);refreshColors();renderPalette();}});
$('colors-reset').addEventListener('click',()=>{if(confirm('Восстановить исходные цвета, не меняя макеты?')){colorDoc=defaults();paletteIndex=8;refreshColors();renderTheme();renderPalette();renderAppearance();}});
$('colors-export').addEventListener('click',()=>{const url=URL.createObjectURL(new Blob([JSON.stringify(normalizeColors(colorDoc),null,2)+'\n'],{type:'application/json'}));const a=document.createElement('a');a.href=url;a.download='mr-design-colors-v1.json';document.body.append(a);a.click();a.remove();setTimeout(()=>URL.revokeObjectURL(url),1000);});
$('colors-import').addEventListener('click',()=>$('colors-file').click());
$('colors-file').addEventListener('change',async e=>{const file=e.target.files[0];e.target.value='';if(!file)return;try{if(file.size>1024*1024)throw Error('Файл больше 1 МБ');colorDoc=normalizeColors(JSON.parse(await file.text()));paletteIndex=Math.min(8,colorDoc.palette.length-1);refreshColors();renderTheme();renderPalette();renderAppearance();toast('Цвета импортированы');}catch(err){toast('Импорт цветов отклонён: '+err.message);}});
themeVars();renderTheme();renderPalette();
rebuildAssetList();
setMode('medium');
if(savedGroup)restoreGroup(savedGroup);
refreshRecovery();
const catalogReady=loadAssets();
fetch('./revision.json',{cache:'no-cache'}).then(async response=>{if(!response.ok)return;const value=await response.json();if(/^[a-f0-9]{40}$/.test(value.commit||''))$('baseline-status').textContent+=' · '+value.commit.slice(0,8);}).catch(()=>{});
