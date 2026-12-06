// Browser-only snapshot of native DesignTokens::slate, Controls.h, ConceptSkin.h,
// ObjectPalette.h and Desktop.cpp at d4fa6943af245ef494702f33ea9f15a21f40303f. No native consumer yet.
// State samples (record/monitor etc.) are previews, not live DAW state.
export const DEFAULT_THEME=Object.freeze({
  "canvas": "#1A1E24",
  "window": "#22272E",
  "panel": "#22272E",
  "raised": "#2C323A",
  "text": "#EEF2F7",
  "muted": "#A3AEBC",
  "border": "#46505C",
  "separator": "#353C46",
  "focus": "#6FA9FF",
  "on": "#5FC29A",
  "error": "#E27A66",
  "warning": "#E7B964",
  "channel": "#2F3841",
  "channelButton": "#39434E",
  "channelText": "#F5F5F5",
  "channelSelection": "#91BBEE",
  "controlRail": "#111720",
  "controlFill": "#00B8EF",
  "controlThumb": "#2D394E",
  "controlStroke": "#A9BFDC",
  "controlScale": "#7188AB",
  "meterOff": "#192333",
  "meterLow": "#00B8EF",
  "meterMid": "#24D67C",
  "meterHigh": "#E2B44A",
  "meterPeak": "#F04459",
  "muteActive": "#D94747",
  "soloActive": "#D5B63E",
  "recordActive": "#D94747",
  "monitorActive": "#6FA9FF",
  "activeText": "#212830",
  "freeze": "#8FD8FF"
});
export const DEFAULT_PALETTE=Object.freeze([
  {
    "name": "Cyan",
    "hex": "#00B8EF"
  },
  {
    "name": "Pale Blue",
    "hex": "#91BBEE"
  },
  {
    "name": "Purple",
    "hex": "#B45DF0"
  },
  {
    "name": "Rose",
    "hex": "#F04459"
  },
  {
    "name": "Amber",
    "hex": "#E2B44A"
  },
  {
    "name": "Yellow",
    "hex": "#F0D447"
  },
  {
    "name": "Green",
    "hex": "#24D67C"
  },
  {
    "name": "Graphite",
    "hex": "#192333"
  },
  {
    "name": "Azure",
    "hex": "#3797EF"
  },
  {
    "name": "Indigo",
    "hex": "#777DE8"
  },
  {
    "name": "Lavender",
    "hex": "#C58EE9"
  },
  {
    "name": "Pink",
    "hex": "#EC83B8"
  },
  {
    "name": "Orange",
    "hex": "#EF934D"
  },
  {
    "name": "Lemon",
    "hex": "#D7E46A"
  },
  {
    "name": "Lime",
    "hex": "#96D75E"
  },
  {
    "name": "Mint",
    "hex": "#77D6AF"
  },
  {
    "name": "Teal",
    "hex": "#36B9B7"
  },
  {
    "name": "Ice",
    "hex": "#8FD5DF"
  },
  {
    "name": "Periwinkle",
    "hex": "#A3B0EC"
  },
  {
    "name": "Mauve",
    "hex": "#C578B4"
  },
  {
    "name": "Coral",
    "hex": "#EF8274"
  },
  {
    "name": "Sand",
    "hex": "#DAC290"
  },
  {
    "name": "Olive",
    "hex": "#9CB877"
  },
  {
    "name": "Slate",
    "hex": "#8295AD"
  },
  {
    "name": "Deep Blue",
    "hex": "#385AA8"
  },
  {
    "name": "Deep Violet",
    "hex": "#6A4694"
  },
  {
    "name": "Plum",
    "hex": "#954D7D"
  },
  {
    "name": "Brick",
    "hex": "#AF594D"
  },
  {
    "name": "Ochre",
    "hex": "#AF8745"
  },
  {
    "name": "Forest",
    "hex": "#47885F"
  },
  {
    "name": "Ocean",
    "hex": "#397F91"
  },
  {
    "name": "Silver",
    "hex": "#B8C4D1"
  }
].map(Object.freeze));
export const HEX=/^#[0-9a-f]{6}$/i;
export const STATES=['normal','hover','active','disabled'];
export const FIELDS=['background','foreground','border','rail','fill','thumb','scale','meterOff','meterLow','meterMid','meterHigh','meterPeak'];
export const defaults=()=>({schemaVersion:1,theme:{...DEFAULT_THEME},palette:DEFAULT_PALETTE.map(s=>({...s})),overrides:{}});
const validHex=v=>typeof v==='string'&&HEX.test(v);
const object=v=>v&&typeof v==='object'&&!Array.isArray(v);
export function normalizeColors(input){
  if(!object(input)||input.schemaVersion!==1||!object(input.theme)||!Array.isArray(input.palette)||!object(input.overrides))throw Error('Неверный формат цветов');
  const next=defaults();
  for(const [key,value] of Object.entries(input.theme)){
    if(!Object.hasOwn(DEFAULT_THEME,key)||!validHex(value))throw Error('Неверный цвет темы: '+key);
    next.theme[key]=value.toUpperCase();
  }
  if(input.palette.length<8||input.palette.length>32)throw Error('Палитра: от 8 до 32 цветов');
  next.palette=input.palette.map(s=>{
    if(!object(s)||typeof s.name!=='string'||!s.name.trim()||s.name.length>40||!validHex(s.hex))throw Error('Неверный цвет палитры');
    return {name:s.name.trim(),hex:s.hex.toUpperCase()};
  });
  for(const [key,states] of Object.entries(input.overrides)){
    if(!new RegExp('^(audio|instrument|bus|folder|folder-bus|fx)/(compact|medium|expanded)/[a-z0-9_-]{1,120}
    const resolved={};
    for(const [state,parts] of Object.entries(states)){
      if(!STATES.includes(state)||!object(parts))throw Error('Неверное состояние');
      const clean={};
      for(const [part,value] of Object.entries(parts)){
        if(!FIELDS.includes(part)||!validHex(value))throw Error('Неверный цвет элемента');
        clean[part]=value.toUpperCase();
      }
      if(Object.keys(clean).length)resolved[state]=clean;
    }
    if(Object.keys(resolved).length)next.overrides[key]=resolved;
  }
  return next;
}
export function moveSwatch(palette,index,delta){
  const to=index+delta;
  if(index<0||index>=palette.length||to<0||to>=palette.length)return index;
  [palette[index],palette[to]]=[palette[to],palette[index]];
  return to;
}
export function contrastInk(hex,background='#1A1E24',alpha=.72){
  const rgb=h=>[1,3,5].map(i=>parseInt(h.slice(i,i+2),16)/255);
  const lum=rgb=>rgb.map(v=>v<=.04045?v/12.92:((v+.055)/1.055)**2.4).reduce((a,v,i)=>a+v*[.2126,.7152,.0722][i],0);
  const bg=rgb(background),l=lum(rgb(hex).map((v,i)=>v*alpha+bg[i]*(1-alpha)));
  const light=lum(rgb('#DCE3EA')),dark=lum(rgb('#111720'));
  return (light+.05)/(l+.05)>(l+.05)/(dark+.05)?'#DCE3EA':'#111720';
}
export function partsFor(el,role){
  if(role==='color')return ['background'];
  if(role==='freeze'||role==='frozen'||role==='icon'||el.kind==='asset'||role==='instrument-editor')return ['foreground','background','border'];
  if(el.kind==='fader')return ['rail','fill','thumb','scale'];
  if(el.kind==='meter')return ['meterOff','meterLow','meterMid','meterHigh','meterPeak'];
  if(el.kind==='label')return ['foreground','background'];
  return ['background','foreground','border'];
}
export function inherited(el,role,part,t,state,objectColor){
  if(role==='color'&&part==='background')return objectColor;
  if(el.kind==='fader')return el.faderVisual?.[({rail:'trackColor',fill:'fillColor',thumb:'thumbColor',scale:'scaleColor'})[part]]||t[({rail:'controlRail',fill:'controlFill',thumb:'controlThumb',scale:'controlScale'})[part]];
  if(el.kind==='meter')return t[part];
  if(part==='foreground'){
    if(role==='freeze'||role==='frozen')return t.freeze;
    if(state==='active'&&['mute','solo','record','monitor'].includes(role))return t.activeText;
    return t.channelText;
  }
  if(part==='border')return t.border;
  if(state==='active'&&['mute','solo','record','monitor'].includes(role))return t[role+'Active'];
  if(state==='hover'&&part==='background'){
    const h=t.channelButton;return '#'+[1,3,5].map(i=>Math.round(parseInt(h.slice(i,i+2),16)*.94+255*.06).toString(16).padStart(2,'0')).join('').toUpperCase();
  }
  return t.channelButton;
}
export function resolvePart(doc,key,el,role,part,state,objectColor){
  const o=doc.overrides[key];
  return o?.[state]?.[part]??o?.normal?.[part]??inherited(el,role,part,doc.theme,state,objectColor);
}
,'i').test(key)||!object(states))throw Error('Неверная роль: '+key);
    const resolved={};
    for(const [state,parts] of Object.entries(states)){
      if(!STATES.includes(state)||!object(parts))throw Error('Неверное состояние');
      const clean={};
      for(const [part,value] of Object.entries(parts)){
        if(!FIELDS.includes(part)||!validHex(value))throw Error('Неверный цвет элемента');
        clean[part]=value.toUpperCase();
      }
      if(Object.keys(clean).length)resolved[state]=clean;
    }
    if(Object.keys(resolved).length)next.overrides[key]=resolved;
  }
  return next;
}
export function moveSwatch(palette,index,delta){
  const to=index+delta;
  if(index<0||index>=palette.length||to<0||to>=palette.length)return index;
  [palette[index],palette[to]]=[palette[to],palette[index]];
  return to;
}
export function contrastInk(hex,background='#1A1E24',alpha=.72){
  const rgb=h=>[1,3,5].map(i=>parseInt(h.slice(i,i+2),16)/255);
  const lum=rgb=>rgb.map(v=>v<=.04045?v/12.92:((v+.055)/1.055)**2.4).reduce((a,v,i)=>a+v*[.2126,.7152,.0722][i],0);
  const bg=rgb(background),l=lum(rgb(hex).map((v,i)=>v*alpha+bg[i]*(1-alpha)));
  const light=lum(rgb('#DCE3EA')),dark=lum(rgb('#111720'));
  return (light+.05)/(l+.05)>(l+.05)/(dark+.05)?'#DCE3EA':'#111720';
}
export function partsFor(el,role){
  if(role==='color')return ['background'];
  if(role==='freeze'||role==='frozen'||role==='icon'||el.kind==='asset'||role==='instrument-editor')return ['foreground','background','border'];
  if(el.kind==='fader')return ['rail','fill','thumb','scale'];
  if(el.kind==='meter')return ['meterOff','meterLow','meterMid','meterHigh','meterPeak'];
  if(el.kind==='label')return ['foreground','background'];
  return ['background','foreground','border'];
}
export function inherited(el,role,part,t,state,objectColor){
  if(role==='color'&&part==='background')return objectColor;
  if(el.kind==='fader')return el.faderVisual?.[({rail:'trackColor',fill:'fillColor',thumb:'thumbColor',scale:'scaleColor'})[part]]||t[({rail:'controlRail',fill:'controlFill',thumb:'controlThumb',scale:'controlScale'})[part]];
  if(el.kind==='meter')return t[part];
  if(part==='foreground'){
    if(role==='freeze'||role==='frozen')return t.freeze;
    if(state==='active'&&['mute','solo','record','monitor'].includes(role))return t.activeText;
    return t.channelText;
  }
  if(part==='border')return t.border;
  if(state==='active'&&['mute','solo','record','monitor'].includes(role))return t[role+'Active'];
  return t.channelButton;
}
export function resolvePart(doc,key,el,role,part,state,objectColor){
  const o=doc.overrides[key];
  return o?.[state]?.[part]??o?.normal?.[part]??inherited(el,role,part,doc.theme,state,objectColor);
}
