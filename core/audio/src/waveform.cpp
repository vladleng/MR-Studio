#include <mrs/waveform.hpp>
#include <algorithm>
#include <stdexcept>
#include <limits>
#include <cmath>
namespace mrs::audio {
Waveform::Waveform(const AudioData& data, std::shared_ptr<std::atomic<bool>> cancel) : frames_(data.frames()), channels_(data.channels) {
    data.validate();
    // Cap peak storage to <= 65536 total base bins, independent of duration.
    while ((frames_+bin_frames_-1)/bin_frames_ > 65536/channels_) bin_frames_ *= 2;
    const auto count = static_cast<std::size_t>((frames_+bin_frames_-1)/bin_frames_);
    levels_.emplace_back(count*channels_,Peak{std::numeric_limits<float>::max(),std::numeric_limits<float>::lowest()});
    std::vector<float> block;
    if (data.file) block.resize(static_cast<std::size_t>(8192)*channels_);
    for (Sample first = 0; first < frames_; first += 8192) {
        if (cancel && cancel->load()) throw std::runtime_error("waveform cancelled");
        const auto frames = std::min(Sample{8192},frames_-first);
        if (data.file) data.file->read(first,std::span<float>(block).first(static_cast<std::size_t>(frames)*channels_));
        for (Sample f = 0; f < frames; ++f) for (std::uint32_t c = 0; c < channels_; ++c) {
            const auto v = data.file ? block[static_cast<std::size_t>(f)*channels_+c] :
                data.samples[static_cast<std::size_t>(first+f)*channels_+c];
            auto& p = levels_.front()[static_cast<std::size_t>((first+f)/bin_frames_)*channels_+c];
            p.minimum = std::min(p.minimum,v); p.maximum = std::max(p.maximum,v);
        }
    }
    std::size_t bins = count;
    while (bins > 1) {
        const auto next = (bins+1)/2;
        std::vector<Peak> level(next*channels_);
        for (std::size_t b = 0; b < next; ++b) for (std::uint32_t c = 0; c < channels_; ++c) {
            auto p = levels_.back()[b*2*channels_+c];
            if (b*2+1 < bins) {
                const auto q = levels_.back()[(b*2+1)*channels_+c];
                p.minimum = std::min(p.minimum,q.minimum); p.maximum = std::max(p.maximum,q.maximum);
            }
            level[b*channels_+c] = p;
        }
        levels_.push_back(std::move(level)); bins = next;
    }
}
void Waveform::replace_regions(const AudioData& data,
        std::span<const std::pair<Sample,Sample>> dirty,
        std::shared_ptr<std::atomic<bool>> cancel) {
    data.validate();
    if(data.frames()!=frames_||data.channels!=channels_)
        throw std::invalid_argument("waveform replacement geometry mismatch");
    std::vector<std::pair<Sample,Sample>> bins;
    for(const auto& [begin,end]:dirty){
        if(begin<0||end>frames_||end<=begin)throw std::invalid_argument("invalid waveform dirty range");
        bins.emplace_back(begin/bin_frames_,(end+bin_frames_-1)/bin_frames_);
    }
    std::sort(bins.begin(),bins.end());
    std::vector<std::pair<Sample,Sample>> merged;
    for(const auto& region:bins){
        if(!merged.empty()&&region.first<=merged.back().second)
            merged.back().second=std::max(merged.back().second,region.second);
        else merged.push_back(region);
    }
    std::vector<float> block;
    if(data.file)block.resize(static_cast<std::size_t>(8192)*channels_);
    for(const auto& [first_bin,last_bin]:merged){
        const auto first=first_bin*bin_frames_;
        const auto end=std::min(frames_,last_bin*bin_frames_);
        for(auto bin=first_bin;bin<last_bin;++bin)
            for(std::uint32_t c=0;c<channels_;++c)
                levels_.front()[static_cast<std::size_t>(bin)*channels_+c]=
                    {std::numeric_limits<float>::max(),std::numeric_limits<float>::lowest()};
        for(auto at=first;at<end;){
            if(cancel&&cancel->load())throw std::runtime_error("waveform cancelled");
            const auto count=std::min(Sample{8192},end-at);
            if(data.file)data.file->read(at,std::span<float>(block).first(static_cast<std::size_t>(count)*channels_));
            for(Sample f=0;f<count;++f)for(std::uint32_t c=0;c<channels_;++c){
                const auto value=data.file?block[static_cast<std::size_t>(f)*channels_+c]:
                    data.samples[static_cast<std::size_t>(at+f)*channels_+c];
                auto& p=levels_.front()[static_cast<std::size_t>((at+f)/bin_frames_)*channels_+c];
                p.minimum=std::min(p.minimum,value);p.maximum=std::max(p.maximum,value);
            }
            at+=count;
        }
    }
    // Update only ancestors of changed base bins. No additional PCM reads.
    for(std::size_t level=1;level<levels_.size();++level){
        const auto child_count=levels_[level-1].size()/channels_;
        for(auto& region:merged){region.first/=2;region.second=(region.second+1)/2;}
        for(const auto& [first,last]:merged)for(auto bin=first;bin<last;++bin){
            if(cancel&&cancel->load())throw std::runtime_error("waveform cancelled");
            const auto index=static_cast<std::size_t>(bin);
            for(std::uint32_t c=0;c<channels_;++c){
                auto p=levels_[level-1][index*2*channels_+c];
                if(index*2+1<child_count){
                    const auto q=levels_[level-1][(index*2+1)*channels_+c];
                    p.minimum=std::min(p.minimum,q.minimum);p.maximum=std::max(p.maximum,q.maximum);
                }
                levels_[level][index*channels_+c]=p;
            }
        }
    }
}
Peak Waveform::display(double begin, double end, std::uint32_t channel) const {
    if(channel>=channels_)throw std::invalid_argument("invalid waveform channel");
    if(!std::isfinite(begin)||!std::isfinite(end)||end<=begin||end<=0||begin>=frames_)return {};
    begin=std::max(0.,begin);end=std::min(static_cast<double>(frames_),end);
    if(end-begin>=bin_frames_)return range(static_cast<Sample>(std::floor(begin)),static_cast<Sample>(std::ceil(end)),channel);
    const auto& bins=levels_.front();const auto count=bins.size()/channels_;
    const double at=std::clamp((begin+end)*.5/bin_frames_-.5,0.,static_cast<double>(count-1));
    const auto index=static_cast<std::size_t>(at),next=std::min(index+1,count-1);
    const auto a=bins[index*channels_+channel],b=bins[next*channels_+channel];
    const double fraction=at-index,w=fraction*fraction*(3.-2.*fraction);
    return {static_cast<float>(a.minimum+(b.minimum-a.minimum)*w),static_cast<float>(a.maximum+(b.maximum-a.maximum)*w)};
}
Peak Waveform::range(Sample begin, Sample end, std::uint32_t channel) const {
    if (channel >= channels_) throw std::invalid_argument("invalid waveform channel");
    begin = std::clamp(begin,Sample{0},frames_); end = std::clamp(end,Sample{0},frames_);
    if (end <= begin) return {};
    std::size_t a = static_cast<std::size_t>(begin/bin_frames_), b = static_cast<std::size_t>((end+bin_frames_-1)/bin_frames_);
    Peak p{std::numeric_limits<float>::max(),std::numeric_limits<float>::lowest()};
    // Exact union of base bins, O(log bins); no allocation or PCM scan in paint.
    while (a < b) {
        std::size_t level = 0, block = 1;
        while (level+1 < levels_.size() && a%(block*2) == 0 && block*2 <= b-a) { ++level; block *= 2; }
        const auto q = levels_[level][(a/block)*channels_+channel];
        p.minimum = std::min(p.minimum,q.minimum); p.maximum = std::max(p.maximum,q.maximum); a += block;
    }
    return p;
}
} // namespace mrs::audio
