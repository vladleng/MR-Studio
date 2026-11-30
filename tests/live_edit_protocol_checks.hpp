#pragma once
#include "../apps/studio-juce/src/LiveEditProtocol.h"
namespace ui::live::test {
inline void editProtocol() {
    const auto check=[](bool condition,const char* message){if(!condition)throw std::runtime_error(message);};
    auto state=empty();const auto id=addItem(state,"Protocol");
    auto opaque=object();put(opaque,"preset",juce::String::repeatedString("opaque-preset-",32768));
    put(state,"opaque",opaque);
    const EditPath notes{"items",EditStep::id(id),"notes"};
    auto patch=valuePatch(state,notes,juce::String::fromUTF8("Notes: Привет\n\"quoted\"\\path"));
    juce::String controls;
    for(int code=1;code<32;++code)controls+=juce::String::charToString(static_cast<juce::juce_wchar>(code));
    controls+=juce::String::fromUTF8("\"\\ Привет \xe2\x80\xa8 \xf0\x9f\x8e\xb8");
    for(const juce::var& value:juce::Array<juce::var>{controls,juce::JSON::parse("[null,true,1.25,{},[\"x\"]]")})
        for(std::size_t depth=0;depth<8;++depth)
            check(editJsonBytes(value,depth)==static_cast<std::int64_t>(juce::JSON::toString(value,
                juce::JSON::FormatOptions().withIndentLevel(static_cast<int>(depth*2))).getNumBytesAsUTF8()),
                "Fast size accounting matches JUCE for every control escape, Unicode, arrays and indentation");
    const auto beforeBytes=editJsonBytes(state);
    check(beforeBytes==static_cast<std::int64_t>(juce::JSON::toString(state).getNumBytesAsUTF8()),
          "Streaming JSON byte count matches the actual JUCE serializer");
    auto edited=patch.apply(state,true);
    check(find(state,"items",id)["notes"].toString().isEmpty(),"Patch never mutates its input/snapshot");
    check(edited["opaque"].getDynamicObject()==state["opaque"].getDynamicObject(),
          "Path copy retains the untouched opaque subtree");
    check(edited["channels"].getArray()==state["channels"].getArray(),"Path copy retains unrelated channel state");
    check(editJsonBytes(edited)-beforeBytes==patchByteDelta(state,patch,true),"Notes JSON delta includes UTF-8 and escaping exactly");
    check(sameShowValue(patch.apply(edited,false),state),"Undo returns to the exact original show");
    auto stale=replaceEditValue(state,notes,{true,"A concurrent edit"});bool rejected=false;
    try{patch.apply(stale,true);}catch(const std::exception&){rejected=true;}
    check(rejected&&find(stale,"items",id)["notes"].toString()=="A concurrent edit","Stale field cannot overwrite a newer value");
    const auto second=addItem(state,"Second");
    auto reordered=shallowEditCopy(state);
    auto items=*state["items"].getArray();items.swap(0,1);put(reordered,"items",items);
    edited=patch.apply(reordered,true);
    check(find(edited,"items",id)["notes"].toString()==patch.after.value.toString()&&
          find(edited,"items",second)["notes"].toString().isEmpty(),"Stable IDs survive array reordering");
    for(const auto& path:std::vector<EditPath>{{"performance","newMap","child","name"},
             {"performance","newMap"},{"items",EditStep::id(id),"optional"}}) {
        for(const juce::var& value:juce::Array<juce::var>{juce::var(),true,juce::JSON::parse("{\"rows\":[{\"name\":\"a\"},{\"name\":\"b\"}]}"),juce::Array<juce::var>{}}) {
            const auto change=valuePatch(state,path,value);const auto next=change.apply(state,true);
            check(editJsonBytes(next)-editJsonBytes(state)==patchByteDelta(state,change,true),
                  "Property creation delta includes keys, commas and nesting indentation");
            check(editJsonBytes(state)-editJsonBytes(next)==patchByteDelta(next,change,false),"Property removal delta is exact");
            check(sameShowValue(change.apply(next,false),state),"Undo removes newly-created parents and distinguishes absent/null");
        }
    }
    check(!valuePatch(state,notes,find(state,"items",id)["notes"]).changed(),"Unchanged input creates no edit");
    check(checkedEditBytes(maximumShowBytes-1,1)==maximumShowBytes,"Exact 64 MiB boundary is allowed");
    rejected=false;try{checkedEditBytes(maximumShowBytes,1);}catch(const std::exception&){rejected=true;}
    check(rejected,"Growing beyond 64 MiB is rejected");
    EditRevisions revisions;revisions.publish(EditImpact::notes);
    check(revisions.mutation==1&&revisions.timeline==0&&revisions.cards==0&&revisions.metadata==0,
          "Notes notification never invalidates layout or structural cards");
    revisions.publish(EditImpact::metadata|EditImpact::paint);
    check(revisions.metadata==1&&revisions.paint==1&&revisions.timeline==0&&revisions.cards==0,
          "Metadata notification repaints without rebuilding geometry/cards");
    EditByteBudget budget;EditStamp stamp;
    budget.remember(stamp,123);
    check(budget.get(stamp)==123,"Byte budget is available only for its exact stamp");
    for(int domain=0;domain<6;++domain) {
        auto changed=stamp;
        switch(domain){case 0:++changed.generation;break;case 1:++changed.structure;break;
            case 2:++changed.mix;break;case 3:++changed.fold;break;case 4:++changed.playback;break;default:++changed.patch;break;}
        check(!budget.get(changed),"Every persisted edit domain invalidates a stale byte count");
    }
    {
        // JUCE 9 compares DynamicObjects/arrays by value in setProperty.
        // Preparing a drop must not mutate the published Show or bypass Undo.
        auto orderState=empty();
        const auto firstItem=addItem(orderState,"A");
        const auto lastItem=addItem(orderState,"Z");
        insertEntry(orderState,firstItem);insertEntry(orderState,lastItem);
        const auto listId=orderState["activeSetlist"].toString();
        const auto originalOrder=orderState.clone();
        const auto originalEntries=activeSetlist(orderState)["entries"];
        const auto firstEntry=originalEntries[0]["id"].toString();
        const auto lastEntry=originalEntries[1]["id"].toString();
        const auto insertPatch=setlistDropPatch(orderState,listId,"item",{},lastItem,firstEntry,false);
        check(insertPatch.changed()&&sameShowValue(orderState,originalOrder)&&originalEntries.size()==2,
              "#438 preparing repeat insertion leaves the source untouched and creates an Undo patch");
        const auto inserted=insertPatch.apply(orderState,true);
        const auto insertedEntries=activeSetlist(inserted)["entries"];
        check(insertedEntries.size()==3&&insertedEntries[0]["itemId"].toString()==lastItem&&
              insertedEntries[0]["id"].toString()!=lastEntry&&insertedEntries[2]["id"].toString()==lastEntry,
              "#438 repeated Item keeps distinct Setlist entry identities");
        check(sameShowValue(insertPatch.apply(inserted,false),orderState)&&
              sameShowValue(insertPatch.apply(insertPatch.apply(inserted,false),true),inserted),
              "#438 repeated insertion supports Undo and Redo");
        const auto reorderPatch=setlistDropPatch(orderState,listId,"entry",lastEntry,{},firstEntry,false);
        check(reorderPatch.changed()&&sameShowValue(orderState,originalOrder),
              "#438 preparing reorder must not mutate the source");
        const auto reorderedList=reorderPatch.apply(orderState,true);
        check(activeSetlist(reorderedList)["entries"][0]["id"].toString()==lastEntry&&
              sameShowValue(reorderPatch.apply(reorderedList,false),orderState),
              "#438 reorder preserves entry identity and is Undoable");
        const auto browserPatches=browserMovePatches(orderState,lastItem,false,firstItem,BrowserDropMode::before);
        check(!browserPatches.empty()&&sameShowValue(orderState,originalOrder),
              "#438 Browser draft must detach equal row arrays before mutation");
        auto reorderedBrowser=orderState;
        for(const auto& change:browserPatches)reorderedBrowser=change.apply(reorderedBrowser,true);
        check(browserSiblings(reorderedBrowser,{}).front().id==lastItem,
              "#438 Browser patch places the Item in the requested slot");
        for(auto it=browserPatches.rbegin();it!=browserPatches.rend();++it)
            reorderedBrowser=it->apply(reorderedBrowser,false);
        check(sameShowValue(reorderedBrowser,orderState),"#438 Browser order Undo restores the source");
    }
    const auto containerPatch=valuePatch(state,{"performance","newContainer"},juce::JSON::parse("{\"value\":1}"));
    auto containerModel=containerPatch.apply(state,true);
    auto mutableLeaf=containerModel["performance"]["newContainer"];
    put(mutableLeaf,"value",2);
    check(static_cast<int>(containerPatch.after.value["value"])==1,"Mutable model leaves never alias Undo snapshots");
    saveItem(state,id);auto baseline=itemMetadataDirtyState(state,id);
    for(const char* key:{"name","key","notes"}) {
        const auto changed=valuePatch(state,{"items",EditStep::id(id),key},"Changed").apply(state,true);
        check(baseline.dirty(changed,id)==itemDirty(changed,id),"Bounded metadata dirty index agrees with canonical saved content");
    }
}
}
