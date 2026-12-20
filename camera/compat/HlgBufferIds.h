#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace pdx217::hlg {
// Sony's native encoder returns zero IDs even when the client submitted a cached buffer.
class EncoderIds {
public:
    bool configure(const std::set<int32_t>& streams) {
        std::lock_guard lock(mLock);
        if (!mPending.empty() || mPoisoned) return false;
        mStreams=streams;
        return true;
    }

    bool idle() {
        std::lock_guard lock(mLock);
        return mPending.empty() && !mPoisoned;
    }

    bool remember(uint32_t frame,int32_t stream,uint64_t id) {
        std::lock_guard lock(mLock);
        if (!mStreams.count(stream)) return true;
        if (mPoisoned || !id || mPending.size()>=1024) return false;
        return mPending.emplace(std::make_pair(frame,stream),id).second;
    }

    void cancel(uint32_t frame,bool uncertain=false) {
        std::lock_guard lock(mLock);
        if (uncertain && !mStreams.empty()) mPoisoned=true;
        auto it=mPending.lower_bound({frame,INT32_MIN});
        while (it!=mPending.end() && it->first.first==frame)
            it=mPending.erase(it);
    }

    bool finish(uint32_t frame,int32_t stream,uint64_t backendId,uint64_t& clientId) {
        std::lock_guard lock(mLock);
        clientId=backendId;
        if (!mStreams.count(stream)) return true;
        const auto it=mPending.find({frame,stream});
        if (it==mPending.end() || (backendId && backendId!=it->second)) return false;
        clientId=it->second;
        mPending.erase(it);
        return true;
    }

private:
    std::mutex mLock;
    std::set<int32_t> mStreams;
    std::map<std::pair<uint32_t,int32_t>,uint64_t> mPending;
    bool mPoisoned=false;
};
} // namespace pdx217::hlg
