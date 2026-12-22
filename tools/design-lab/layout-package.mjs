// Portable Design Lab document. The geometry inside retains the native v1 contract.
import {normalizeLayout,TRACK_TYPES,groupRows,isGroupFolder} from './layout-model.mjs';
import {normalizeColors} from './color-model.mjs';

export const PACKAGE_KIND='mr-design-lab.layout';
export const MAX_LAYOUT_BYTES=1024*1024;
export const MAX_PACKAGE_BYTES=8*MAX_LAYOUT_BYTES;
const MAX_SVG_BYTES=256*1024;
const MAX_ICONS=512;
const FREEZE_ICON='icons/octicons/north-star-16';
const bytes=value=>new TextEncoder().encode(value).length;

export function requiredIcons(layout){
  const ids=new Set([FREEZE_ICON]);
  for(const profiles of [layout.profiles,...Object.values(layout.trackTypes)])
    for(const profile of Object.values(profiles))
      for(const element of profile.elements)if(element.assetId)ids.add(element.assetId);
  return [...ids].sort();
}
function integer(value,min,max){
  if(!Number.isSafeInteger(value)||value<min||value>max)throw Error('Некорректный параметр группы треков');
  return value;
}
export function normalizeGroup(group){
  if(!group||!Array.isArray(group.tracks)||group.tracks.length>64||typeof group.active!=='boolean')
    throw Error('Некорректная группа треков');
  const ids=new Map();
  const tracks=group.tracks.map(row=>{
    if(!row||!/^t[1-9][0-9]{0,8}$/.test(row.id)||typeof row.id!=='string'||ids.has(row.id)||
       !TRACK_TYPES.includes(row.type)||typeof row.name!=='string'||row.name.length>128||
       (row.parent!==null&&typeof row.parent!=='string')||
       (row.collapsed!==undefined&&typeof row.collapsed!=='boolean'))throw Error('Некорректная строка группы треков');
    const result={id:row.id,type:row.type,name:row.name,parent:row.parent,collapsed:row.collapsed===true};
    ids.set(row.id,result);return result;
  });
  if(tracks.some(row=>row.parent!==null&&!isGroupFolder(ids.get(row.parent)?.type))||
     groupRows(tracks,true).length!==tracks.length||
     (group.selected!==null&&!ids.has(group.selected)))throw Error('Некорректная вложенность группы треков');
  return {active:group.active,height:integer(group.height,40,360),indent:integer(group.indent,0,24),selected:group.selected,tracks};
}
function normalizeIcons(layout,icons){
  const ids=requiredIcons(layout);
  if(ids.length>MAX_ICONS||!Array.isArray(icons)||icons.length!==ids.length)throw Error('Неполный набор SVG');
  const expected=new Set(ids),found=new Map();
  for(const item of icons){
    if(!item||!expected.has(item.id)||found.has(item.id)||typeof item.svg!=='string'||
       bytes(item.svg)>MAX_SVG_BYTES||!/^(?:\s*<\?xml[^?]*\?>)?\s*(?:<!--[\s\S]*?-->\s*)*<svg[\s>]/i.test(item.svg))
      throw Error('Некорректная или повторяющаяся SVG-иконка');
    found.set(item.id,{id:item.id,svg:item.svg});
  }
  return ids.map(id=>found.get(id));
}
export function normalizePackage(value){
  if(value?.kind!==PACKAGE_KIND||value.schemaVersion!==1)throw Error('Неподдерживаемая версия полного макета');
  const layout=normalizeLayout(value.layout),colors=normalizeColors(value.colors),group=normalizeGroup(value.group);
  return {kind:PACKAGE_KIND,schemaVersion:1,layout,colors,group,icons:normalizeIcons(layout,value.icons)};
}
export async function makePackage({layout,colors,group},readSvg){
  const cleanLayout=normalizeLayout(layout),cleanColors=normalizeColors(colors),cleanGroup=normalizeGroup(group);
  const ids=requiredIcons(cleanLayout);
  if(ids.length>MAX_ICONS)throw Error('Слишком много SVG-иконок');
  const icons=[];
  // Bound simultaneous requests without changing the order in the exported document.
  for(let i=0;i<ids.length;i+=8)
    icons.push(...await Promise.all(ids.slice(i,i+8).map(async id=>({id,svg:await readSvg(id)}))));
  return normalizePackage({kind:PACKAGE_KIND,schemaVersion:1,layout:cleanLayout,colors:cleanColors,group:cleanGroup,icons});
}
export function serializePackage(value){
  const text=JSON.stringify(value,null,2)+'\n';
  if(bytes(text)>MAX_PACKAGE_BYTES)throw Error('Полный макет больше 8 МБ');
  return text;
}
export function readLayoutExport(text,size=bytes(text)){
  if(size>MAX_PACKAGE_BYTES)throw Error('Файл больше 8 МБ');
  const value=JSON.parse(text);
  if(value?.kind===PACKAGE_KIND)return normalizePackage(value);
  if(size>MAX_LAYOUT_BYTES)throw Error('Старый формат макета больше 1 МБ');
  return {layout:normalizeLayout(value)};
}
// Use SVG only as an image. Never insert an imported SVG into the document DOM.
export const iconImageUrl=svg=>'data:image/svg+xml;charset=utf-8,'+encodeURIComponent(svg);
