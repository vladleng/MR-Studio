/* Preview-only storage namespace; production editor drafts are not touched. */
(()=>{
  const p=Storage.prototype, prefix='mrs-preview-479:', get=p.getItem, set=p.setItem, remove=p.removeItem, key=p.key;
  p.getItem=function(k){return get.call(this,this===localStorage?prefix+k:k)};
  p.setItem=function(k,v){return set.call(this,this===localStorage?prefix+k:k,v)};
  p.removeItem=function(k){return remove.call(this,this===localStorage?prefix+k:k)};
  const clear=p.clear;
  p.clear=function(){if(this!==localStorage)return clear.call(this);const keys=[];for(let i=0;i<this.length;i++){const k=key.call(this,i);if(k&&k.startsWith(prefix))keys.push(k)}for(const k of keys)remove.call(this,k)};
})();