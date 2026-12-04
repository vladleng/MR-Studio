import {test} from 'node:test';import assert from 'node:assert/strict';
import {DemoShow,parseShow} from './show-model.mjs';
test('item Playback gain is independent of mixer and other items, bounded and undoable',()=>{const s=new DemoShow(),id=s.doc.items[0].id,channel=s.doc.channels.find(c=>c.type==='Playback').id;const gain=d=>d.items[0].tracks.find(t=>t.channelId===channel).playbackGain;assert.equal(gain(s.doc),0);s.commit(d=>d.items[0].tracks.find(t=>t.channelId===channel).playbackGain=-9);assert.equal(gain(s.doc),-9);assert.equal(s.doc.channels.find(c=>c.id===channel).gain,0);assert.equal(s.doc.items[1].tracks.find(t=>t.channelId===channel).playbackGain,0);assert.equal(gain(parseShow(JSON.stringify(s.doc))),-9);s.undo();assert.equal(gain(s.doc),0);assert.throws(()=>s.commit(d=>d.items[0].tracks[0].playbackGain=100));});

test('legacy snapshot is discarded while both setlists keep the working Item',()=>{
 const show=new DemoShow(),id=show.doc.items[0].id;
 const old=structuredClone(show.doc);
 old.library={[id]:JSON.stringify({items:[structuredClone(old.items[0])]})};
 old.setlists.push({id:'encore',name:'Encore',entries:[{id:'encore-entry',itemId:id}]});
 old.items[0].name='Current name';
 old.items[0].notes='Current note';
 const opened=parseShow(JSON.stringify(old));
 assert.equal(Object.hasOwn(opened,'library'),false);
 const current=new DemoShow(opened);
 const readNames=()=>current.doc.setlists.map(set=>current.doc.items.find(item=>item.id===set.entries[0].itemId).name);
 assert.deepEqual(readNames(),['Current name','Current name']);
 current.commit(d=>{d.items[0].name='Changed';d.items[0].sections[0].name='New intro';});
 assert.deepEqual(readNames(),['Changed','Changed']);
 current.undo();assert.deepEqual(readNames(),['Current name','Current name']);
 current.redo();assert.deepEqual(readNames(),['Changed','Changed']);
 assert.deepEqual(parseShow(JSON.stringify(current.doc)),current.doc);
 assert.equal(current.doc.items[0].notes,'Current note');
});
