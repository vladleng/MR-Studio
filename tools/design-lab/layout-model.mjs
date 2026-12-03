// Browser-side Track Header v1 validation; mirrors TrackHeaderLayout.h semantic roles.
const MODES=["compact","medium","expanded"];
const HEIGHT_LIMITS={"compact":[38,83],"medium":[84,123],"expanded":[124,358]};
const TYPES=new Set(["label","button","badge","fader","meter","asset"]);
export const minElementWidth=e=>e.id.endsWith("-color")?6:8;
function migrateRoles(key,height,elements){
  const mute=elements.find(e=>e.id===key+"-mute");
  const add=(role,kind,x,y,w,h,label,assetId="")=>{
    const id=key+"-"+role, existing=elements.find(e=>e.id===id);
    if(existing){if(existing.kind!==kind)throw Error("Неверная роль: "+id);return;}
    elements.push({id,kind,x,y,w,h,label,visible:true,style:"slide",assetId});
  };
  add("freeze","button",Math.max(0,Math.min(228,mute.x-20)),Math.max(0,Math.min(height-16,mute.y+Math.trunc((mute.h-16)/2))),16,16,"Freeze","icons/octicons/north-star-16");
  add("frozen","badge",231,6,12,12,"Frozen");
  add("color","button",238,2,6,height-4,"Track color");
}
export function normalizeLayout(value){
  if(!value||value.schemaVersion!==1||value.component!=="arrangement.trackHeader"||value.width!==244||!value.profiles)throw Error("Неверный формат Track Header v1");
  const clean={schemaVersion:1,editor:"MR Design Lab / Track Panel",component:"arrangement.trackHeader",assetLibrary:"assets/ui/mr-uds/manifest.json",width:244,profiles:{}};
  for(const key of MODES){
    const p=value.profiles[key], [lo,hi]=HEIGHT_LIMITS[key];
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
      return {id,kind:e.kind,x:e.x,y:e.y,w:e.w,h:e.h,label:String(e.label||"").slice(0,80),visible:e.visible,style,assetId};
    });
    const roles={icon:"asset",name:"label",mute:"button",solo:"button",record:"button",monitor:"button",gain:"fader"};
    for(const [role,kind] of Object.entries(roles))if(ids.get(key+"-"+role)!==kind)throw Error("Отсутствует обязательный контрол: "+key+"-"+role);
    for(const role of key==="compact"?[]:key==="medium"?["pan","meter","input"]:["pan","meter","input","output"])if(!ids.has(key+"-"+role))throw Error("Отсутствует контрол: "+key+"-"+role);
    migrateRoles(key,p.height,elements);
    if(elements.length>100)throw Error("Слишком много элементов после миграции");
    clean.profiles[key]={height:p.height,elements};
  }
  return clean;
}
export function baselineKey(layout){
  const signature=JSON.stringify(normalizeLayout(layout));let hash=2166136261;
  for(let i=0;i<signature.length;i++)hash=Math.imul(hash^signature.charCodeAt(i),16777619)>>>0;
  return "mr-design-lab.track-panel.v2."+hash.toString(16);
}
export function validAssetPath(path){return typeof path==="string"&&/^svg\/[a-z0-9_/-]+\.svg$/i.test(path)&&!path.includes("..");}
