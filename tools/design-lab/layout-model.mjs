// Browser-side Track Header v1 validation; mirrors TrackHeaderLayout.h semantic roles.
export const TRACK_TYPES=["audio","bus","folder","fx","folder-bus","instrument"];
const MODES=["compact","medium","expanded"];
const HEIGHT_LIMITS={"compact":[38,83],"medium":[84,123],"expanded":[124,358]};
const TYPES=new Set(["label","button","badge","fader","meter","asset"]);
export const minElementWidth=e=>/^(compact|medium|expanded)-color$/.test(e.id)?6:8;
export const FADER_NUMBERS={trackHeight:[1,12],fillHeight:[1,12],thumbWidth:[1,18],thumbHeight:[1,28],radius:[0,8]};
export const FADER_COLORS=["trackColor","fillColor","thumbColor","scaleColor"];
export function normalizeFaderVisual(v){
  if(!v||!["micro","slide","precision"].includes(v.preset))throw Error("Неверный вариант фейдера");
  const clean={preset:v.preset};
  for(const [k,[lo,hi]] of Object.entries(FADER_NUMBERS)){
    if(!Number.isInteger(v[k])||v[k]<lo||v[k]>hi)throw Error("Неверный размер "+k);
    clean[k]=v[k];
  }
  for(const k of FADER_COLORS){
    if(typeof v[k]!=="string"||!/^#[0-9a-f]{6}$/i.test(v[k]))throw Error("Неверный цвет "+k);
    clean[k]=v[k];
  }
  if(typeof v.scaleVisible!=="boolean")throw Error("Неверная видимость шкалы");
  clean.scaleVisible=v.scaleVisible;
  return clean;
}
function migrateRoles(key,height,elements){
  const mute=elements.find(e=>e.id===key+"-mute");
  const add=(role,kind,x,y,w,h,label,assetId="")=>{
    const id=key+"-"+role, existing=elements.find(e=>e.id===id);
    if(existing){if(existing.kind!==kind)throw Error("Неверная роль: "+id);return;}
    elements.push({id,kind,x,y,w,h,label,visible:true,style:"slide",assetId});
  };
  add("freeze","button",Math.max(2,Math.min(228,mute.x-20)),Math.max(0,Math.min(height-16,mute.y+Math.trunc((mute.h-16)/2))),16,16,"Freeze","icons/octicons/north-star-16");
  add("frozen","badge",231,6,12,12,"Frozen");
  add("color","button",238,2,6,height-4,"Track color");
}
export function normalizeLayout(value){
  if(!value||value.schemaVersion!==1||value.component!=="arrangement.trackHeader"||value.width!==244||!value.profiles)throw Error("Неверный формат Track Header v1");
  const clean={schemaVersion:1,editor:"MR Design Lab / Track Panel",component:"arrangement.trackHeader",assetLibrary:"assets/ui/mr-uds/manifest.json",width:244,profiles:{}};
  clean.profiles=normalizeProfiles(value.profiles,"audio");
  if(value.trackTypes!==undefined&&(!value.trackTypes||typeof value.trackTypes!=="object"||Array.isArray(value.trackTypes)
      ||Object.keys(value.trackTypes).some(type=>!TRACK_TYPES.slice(1).includes(type))))
    throw Error("Неверные варианты Track Header");
  clean.trackTypes={};
  for(const type of TRACK_TYPES.slice(1)){
    const seed=type==="folder-bus"?clean.trackTypes.bus:clean.profiles;
    const profiles=value.trackTypes?.[type]??Object.fromEntries(MODES.map(key=>[key,variantProfile(seed[key],key,type)]));
    clean.trackTypes[type]=normalizeProfiles(profiles,type);
  }
  return clean;
}

function variantProfile(profile,key,type){
  const excluded=type==="folder"
    ? ["record","monitor","input","output","freeze","frozen","color","meter","gain-value","automation"]
    : type==="instrument"?[]:["record","monitor","input","freeze","frozen"];
  const icon={bus:"bus",folder:"folder",fx:"plugin_fx","folder-bus":"folder",instrument:"track_synth"}[type];
  const name={bus:"Bus 01",folder:"Folder 01",fx:"FX 01","folder-bus":"Folder Bus 01",instrument:"Instrument 01"}[type];
  const elements=profile.elements.filter(e=>!excluded.includes(e.id.slice(key.length+1))).map(e=>{
    if(type==="instrument"&&e.id===key+"-icon")
      return {...e,id:key+"-instrument-editor",kind:"button",x:6,y:2,w:22,h:22,
        label:"Open instrument",assetId:"icons/concept_pack/track_synth"};
    if(type==="instrument"&&e.id===key+"-input")return {...e,label:"MIDI: off"};
    if(e.id===key+"-icon")return {...e,label:name,assetId:"icons/concept_pack/"+icon};
    if(e.id===key+"-name")return {...e,label:name};
    if(e.id===key+"-gain-value")return {...e,label:"0.0 dB"};
    return {...e};
  });
  if(type==="folder"||type==="folder-bus"){
    const label=elements.find(e=>e.id===key+"-name");
    Object.assign(label,{x:58,w:75});
    const graphic=elements.find(e=>e.id===key+"-icon");
    Object.assign(graphic,{x:32,y:3});
    for(const [role,x,label] of [["folder-toggle",6,"⌄"],["folder-menu",216,"⋯"]])
      elements.push({id:key+"-"+role,kind:"button",x,y:3,w:22,h:20,label,visible:true,style:"slide",assetId:""});
  }
  return {height:profile.height,elements};
}

function normalizeProfiles(profiles,type){
  const clean={};
  for(const key of MODES){
    const p=profiles?.[key], [lo,hi]=HEIGHT_LIMITS[key];
    if(!p||!Number.isInteger(p.height)||p.height<lo||p.height>hi||!Array.isArray(p.elements)||p.elements.length>100)throw Error("Некорректный профиль "+key);
    const ids=new Map();
    const elements=p.elements.map(e=>{
      if(!e||!TYPES.has(e.kind)||typeof e.id!=="string")throw Error("Неверный элемент "+key);
      const id=e.kind==="asset"&&e.id.startsWith("svg-")?key+"-"+e.id:e.id;
      if(!id.startsWith(key+"-")||id.length>100||ids.has(id))throw Error("Некорректный ID: "+id);
      if(!["x","y","w","h"].every(k=>Number.isInteger(e[k]))||e.x<0||e.y<0||e.w<minElementWidth({id})||e.h<8||e.x+e.w>244||e.y+e.h>p.height||typeof e.visible!=="boolean")throw Error("Некорректная геометрия: "+id);
      const style=e.style||"slide";
      if(e.kind==="fader"&&!["micro","slide","precision"].includes(style))throw Error("Некорректный фейдер: "+id);
      const assetId=e.assetId||"";
      if(typeof assetId!=="string"||assetId.length>150)throw Error("Некорректный SVG: "+id);
      ids.set(id,e.kind);
      const clean={id,kind:e.kind,x:e.x,y:e.y,w:e.w,h:e.h,label:String(e.label||"").slice(0,80),visible:e.visible,style,assetId};
      if(Object.hasOwn(e,"faderVisual")){
        if(id!==key+"-gain"||e.kind!=="fader")throw Error("Внешний вид фейдера не соответствует роли: "+id);
        clean.faderVisual=normalizeFaderVisual(e.faderVisual);
      }
      return clean;
    });
    const roles={icon:"asset",name:"label",mute:"button",solo:"button",gain:"fader"};
    const canRecord=type==="audio"||type==="instrument";
    if(canRecord)Object.assign(roles,{record:"button",monitor:"button"});
    if(type==="instrument"){
      delete roles.icon;
      roles["instrument-editor"]="button";
    }
    if(type==="folder"||type==="folder-bus")Object.assign(roles,{"folder-toggle":"button","folder-menu":"button"});
    for(const [role,kind] of Object.entries(roles))if(ids.get(key+"-"+role)!==kind)throw Error("Отсутствует обязательный контрол: "+key+"-"+role);
    const extra=key==="compact"?[]:type==="folder"?["pan"]:["pan","meter"];
    if(canRecord&&key!=="compact")extra.push("input");
    if(type!=="folder"&&key==="expanded")extra.push("output");
    for(const role of extra)if(!ids.has(key+"-"+role))throw Error("Отсутствует контрол: "+key+"-"+role);
    if(canRecord)migrateRoles(key,p.height,elements);
    if(type==="folder"){
      const id=key+"-link-bus";
      if(ids.has(id)&&ids.get(id)!=="label")throw Error("Неверная роль: "+id);
      if(!ids.has(id))elements.push({id,kind:"label",x:32,y:Math.min(p.height-14,92),w:180,h:14,
        label:"Link Bus",visible:false,style:"slide",assetId:""});
    }
    if(type!=="folder"){
      const automationId=key+"-automation";
      if(ids.has(automationId)&&ids.get(automationId)!=="button")throw Error("Invalid automation role: "+automationId);
      if(!elements.some(e=>e.id===automationId))elements.push({id:automationId,kind:"button",x:12,y:p.height-19,w:18,h:18,label:"Automation",visible:true,style:"slide",assetId:"icons/concept_pack/automation_normal"});
      const id=key+"-gain-value";
      if(ids.has(id)&&ids.get(id)!=="label")throw Error("Неверная роль: "+id);
      if(!ids.has(id))elements.push({id,kind:"label",x:208,y:Math.min(p.height-10,key==="compact"?48:65),w:34,h:10,
        label:type==="audio"?"−1.8 dB":"0.0 dB",visible:key!=="compact",style:"slide",assetId:""});
    }
    if(elements.length>100)throw Error("Слишком много элементов после миграции");
    clean[key]={height:p.height,elements};
  }
  return clean;
}
export function oldEditorBaseline(layout){
  const old=normalizeLayout(layout);
  delete old.trackTypes;
  for(const [key,p] of Object.entries(old.profiles))p.elements=p.elements.filter(e=>e.id!==key+"-gain-value");
  return old;
}
export function previousVariantBaseline(layout){
  const previous=normalizeLayout(layout);
  delete previous.trackTypes.instrument;
  delete previous.trackTypes["folder-bus"];
  for(const [key,p] of Object.entries(previous.trackTypes.folder))
    p.elements=p.elements.filter(e=>e.id!==key+"-link-bus");
  return previous;
}
export function baselineKey(layout,{previousEditor=false,previousVariants=false}={}){
  const signature=JSON.stringify(previousEditor?oldEditorBaseline(layout):
    previousVariants?previousVariantBaseline(layout):normalizeLayout(layout));let hash=2166136261;
  for(let i=0;i<signature.length;i++)hash=Math.imul(hash^signature.charCodeAt(i),16777619)>>>0;
  return "mr-design-lab.track-panel.v2."+hash.toString(16);
}
export function validAssetPath(path){return typeof path==="string"&&/^svg\/[a-z0-9_/-]+\.svg$/i.test(path)&&!path.includes("..");}


// Group preview is a separate fixture, never part of the layout JSON.
// Row height includes the two-pixel Arrangement separator (Strip height + 2).
export const groupMode = rowHeight => rowHeight-2 < 84 ? 'compact' : rowHeight-2 < 124 ? 'medium' : 'expanded';
export const isGroupFolder = type => type==='folder'||type==='folder-bus';
export function exampleTracks(){
  return [
    {id:'t1',type:'folder',name:'BAND',parent:null,collapsed:false},
    {id:'t2',type:'audio',name:'Guitar',parent:'t1'},
    {id:'t3',type:'instrument',name:'Keys',parent:'t1'},
    {id:'t4',type:'folder-bus',name:'Backing',parent:'t1',collapsed:false},
    {id:'t5',type:'audio',name:'Bass',parent:'t4'},
    {id:'t6',type:'bus',name:'Mix Bus',parent:null},
    {id:'t7',type:'fx',name:'Reverb',parent:null}
  ];
}
export function groupRows(tracks,includeCollapsed=false){
  const result=[],children=new Map(),seen=new Set();
  for(const track of tracks){const siblings=children.get(track.parent)||[];siblings.push(track);children.set(track.parent,siblings);}
  function visit(parent,depth){
    for(const track of children.get(parent)||[]){
      if(seen.has(track.id))continue;
      seen.add(track.id);result.push({...track,depth});
      if(isGroupFolder(track.type)&&(includeCollapsed||!track.collapsed))visit(track.id,depth+1);
    }
  }
  visit(null,0);return result;
}
export function groupRemove(tracks,id){
  const gone=new Set([id]);
  for(const row of groupRows(tracks,true))if(gone.has(row.parent))gone.add(row.id);
  return tracks.filter(row=>!gone.has(row.id));
}
export function groupGeometry(layout,type,rowHeight,depth=0,indent=12){
  const height=Math.max(38,Math.min(358,Math.round(rowHeight)-2));
  const mode=groupMode(height+2),p=(type==='audio'?layout.profiles:layout.trackTypes[type])[mode];
  const offset=Math.min(72,Math.max(0,depth*indent)),width=layout.width-offset;
  const difference=width-layout.width;
  const clamp=(n,lo,hi)=>Math.max(lo,Math.min(hi,n));
  // Arrangement uses the default 12 px step. Other steps are preview-only.
  const elements=p.elements.map(el=>{
    const role=el.id.slice(mode.length+1);let {x,y,w,h}=el;
    if(['mute','solo','record','monitor','pan','freeze','frozen','folder-menu'].includes(role)||
       (['color','icon','instrument-editor','gain-value'].includes(role)&&x>=122))x+=difference;
    else if(['gain','meter','input','output'].includes(role))w+=difference;
    if(role==='color')h+=height-p.height;
    else if(y>=25&&p.height>24){const scale=Math.max(1,height-24)/(p.height-24);y=24+Math.round((y-24)*scale);h=Math.max(8,Math.round(h*scale));}
    const minW=role==='color'?6:8;
    x=clamp(x,0,Math.max(0,width-minW));y=clamp(y,0,Math.max(0,height-8));
    w=clamp(w,minW,Math.max(minW,width-x));h=clamp(h,8,Math.max(8,height-y));
    return {...el,x,y,w,h};
  });
  return {mode,height,width,offset,elements};
}
