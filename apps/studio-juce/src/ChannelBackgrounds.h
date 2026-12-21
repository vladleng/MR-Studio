#pragma once

#include "TrackHeaderLayout.h"
#include "ConceptSkin.h"
#include <MRDesignColors.h>

namespace ui {
// Only the shared channel fills belong to this adapter. Object swatches and
// control states are independent of the channel's background.
struct ChannelBackgrounds {
    using Type = TrackHeaderLayout::Type;
    juce::Colour ordinary{ConceptSkin::channel}, folder{ordinary}, bus{ordinary}, fx{ordinary};

    juce::Colour forType(Type type) const noexcept {
        switch(type){
            case Type::folder:
            case Type::folderBus: return folder;
            case Type::bus: return bus;
            case Type::fx: return fx;
            default: return ordinary;
        }
    }

    static std::optional<ChannelBackgrounds> parse(const juce::String& json) {
        const auto doc = juce::JSON::parse(json);
        const auto version = doc.getProperty("schemaVersion", {});
        const auto theme = doc.getProperty("theme", {});
        const auto overrides = doc.getProperty("channelBackgrounds", juce::var(new juce::DynamicObject()));
        if(!version.isInt() || static_cast<int>(version)!=1 || !theme.isObject() || !overrides.isObject())
            return std::nullopt;

        const auto read = [](const juce::var& value, juce::Colour& dest){
            const auto hex = value.toString();
            if(!value.isString() || hex.length()!=7 || !hex.startsWithChar('#')
               || !hex.substring(1).containsOnly("0123456789abcdefABCDEF"))return false;
            dest = juce::Colour::fromString("ff"+hex.substring(1));
            return true;
        };
        ChannelBackgrounds result;
        if(!read(theme.getProperty("channel", {}),result.ordinary))return std::nullopt;
        result.folder = result.bus = result.fx = result.ordinary;
        for(const auto& item : overrides.getDynamicObject()->getProperties()){
            const auto& role = item.name.toString();
            auto* fill = role=="folder" ? &result.folder : role=="bus" ? &result.bus
                       : role=="fx" ? &result.fx : nullptr;
            if(!fill || !read(item.value,*fill))return std::nullopt;
        }
        return result;
    }

    static std::optional<ChannelBackgrounds> bundled(){
        int size{};
        const auto* data = MRDesignColors::getNamedResource(MRDesignColors::namedResourceList[0],size);
        if(!data || size<=0)return std::nullopt;
        return parse(juce::String::fromUTF8(data,size));
    }
};
}
