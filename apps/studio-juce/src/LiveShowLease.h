#pragma once
#include <juce_core/juce_core.h>
#include <filesystem>
#include <mutex>
#include <set>
#include <stdexcept>

namespace ui::live {
// A Show session owns the same non-blocking lease as a direct export.
// Canonical paths unify relative aliases; Windows paths are case-insensitive.
// The local registry also rejects recursive same-thread/process acquisition
// (native mutexes can be recursive). Acquire and destroy on the owning thread.
inline juce::File canonicalShowFile(const juce::File& file) {
    if(file==juce::File())throw std::runtime_error("Choose a MR Live Show");
    const auto path=std::filesystem::weakly_canonical(
        std::filesystem::path(file.getFullPathName().toWideCharPointer()));
    return juce::File(juce::String(path.wstring().c_str()));
}
class LiveShowLease {
public:
    explicit LiveShowLease(const juce::File& file)
        : key_(key(file)), lock_("MRStudio.LiveShow."+juce::String::toHexString(key_.hashCode64())) {
        std::lock_guard guard(registryMutex());
        if(!registry().insert(key_).second)
            throw std::runtime_error("Show is open or being exported. Close it in MR Live and retry. [local session: "+key_.toStdString()+"]");
        try {
            if(!lock_.enter(0))
                throw std::runtime_error("Show is open or being exported. Close it in MR Live and retry. [interprocess lock: "+key_.toStdString()+"]");
        } catch(...) {
            registry().erase(key_);
            throw;
        }
    }
    ~LiveShowLease() {
        std::lock_guard guard(registryMutex());
        lock_.exit();
        registry().erase(key_);
    }
    LiveShowLease(const LiveShowLease&)=delete;
    LiveShowLease& operator=(const LiveShowLease&)=delete;
    bool matches(const juce::File& file) const { return key_==key(file); }
private:
    static juce::String key(const juce::File& file) {
        const auto path=canonicalShowFile(file).getFullPathName();
#if JUCE_WINDOWS
        return path.toLowerCase();
#else
        return path;
#endif
    }
    static std::mutex& registryMutex() { static std::mutex mutex; return mutex; }
    static std::set<juce::String>& registry() { static std::set<juce::String> keys; return keys; }
    juce::String key_;
    juce::InterProcessLock lock_;
};
} // namespace ui::live
