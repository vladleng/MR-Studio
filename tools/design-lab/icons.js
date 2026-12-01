const ROOT=new URL('../../assets/ui/mr-uds/',import.meta.url);
const $=id=>document.getElementById(id);
let icons=[];
const isOct=a=>a.pack==='octicons';
const valid=a=>a&&typeof a.id==='string'&&typeof a.file==='string'&&/^svg\/[a-z0-9_/-]+\.svg$/i.test(a.file)&&!a.file.includes('..')&&(a.category==='icon'||a.usage==='icon'||a.id.startsWith('icons/'));
function render(){
 const q=$('query').value.trim().toLowerCase(),lib=$('library').value,native=$('native').value;
 document.documentElement.style.setProperty('--size',$('size').value+'px');document.documentElement.style.setProperty('--tint',$('tint').value);
 const filtered=icons.filter(a=>(lib==='all'||(lib==='octicons')===isOct(a))&&(native==='all'||(isOct(a)?a.file.endsWith('-'+native+'.svg'):(a.size?.[0]===Number(native)&&a.size?.[1]===Number(native))))&&(a.id.toLowerCase().includes(q)||a.file.toLowerCase().includes(q)));
 const frag=document.createDocumentFragment();
 for(const a of filtered){const b=document.createElement('button');b.type='button';b.className='card';b.title=a.id;b.setAttribute('aria-label','Копировать путь '+a.id);
 const glyph=document.createElement('span');glyph.className='glyph';glyph.setAttribute('aria-hidden','true');glyph.style.setProperty('--glyph','url("'+new URL(a.file,ROOT).href+'")');
 const name=document.createElement('strong');name.textContent=a.id.split('/').pop();const meta=document.createElement('small');meta.textContent=(isOct(a)?'Octicons':'MR UDS')+' · '+(a.size||[]).join(' × ');b.append(glyph,name,meta);
 b.addEventListener('click',async()=>{const path='assets/ui/mr-uds/'+a.file;$('path').value=path;try{await navigator.clipboard.writeText(path);$('status').textContent='Путь скопирован: '+path;}catch{$('path').focus();$('path').select();$('status').textContent='Путь выделен — Ctrl+C для копирования';}});frag.append(b);}
 $('grid').replaceChildren(frag);$('status').textContent='Показано '+filtered.length+' из '+icons.length+(filtered.length?'':' · ничего не найдено');
}
for(const id of ['query','library','native','size','tint'])$(id).addEventListener('input',render);
$('reset').addEventListener('click',()=>{$('query').value='';$('library').value='all';$('native').value='all';$('size').value='24';$('tint').value='#c9d1d9';$('path').value='';render();});
try{const response=await fetch(new URL('manifest.json',ROOT));if(!response.ok)throw Error('HTTP '+response.status);const manifest=await response.json();icons=manifest.assets.filter(valid);render();}catch(error){$('status').textContent='Каталог недоступен. Открой Design Lab через HTTP: '+error.message;}
