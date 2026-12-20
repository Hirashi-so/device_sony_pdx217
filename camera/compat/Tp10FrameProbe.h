#pragma once

#include "HdrRuntimeProbe.h"

#include <aidl/android/hardware/camera/device/BufferCache.h>
#include <aidl/android/hardware/camera/device/HalStream.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <android/hardware/camera/device/3.2/types.h>
#include <linux/dma-buf.h>
#include <log/log.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <poll.h>
#include <pthread.h>
#include <new>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace pdx217::tp10probe {
namespace ad = aidl::android::hardware::camera::device;
namespace hd = android::hardware::camera::device::V3_2;

class FrameProbe {
    static constexpr uint32_t kTp10 = 0x7fa30c09;
    static constexpr uint32_t kHlg = 0x12060000;
    static constexpr uint32_t kMagic = 0x676d736d;
    static constexpr size_t kMaxBytes = 64 * 1024 * 1024;
    using Key = std::pair<int32_t, uint64_t>;

    struct Dimensions {
        int32_t width, height;
    };

    struct Cached {
        Cached(int fd_, size_t size_, Dimensions dims_)
            : fd(fd_), size(size_), dims(dims_) {}
        ~Cached() { close(fd); }
        const int fd;
        const size_t size;
        const Dimensions dims;
    };

    struct Pending {
        uint64_t id;
        std::shared_ptr<Cached> buffer;
    };

public:
    ~FrameProbe() {
        if (mWorkerStarted) pthread_join(mWorker, nullptr);
    }

    void configure(const ad::StreamConfiguration& request,
                   const std::vector<ad::HalStream>& result) {
        std::lock_guard lock(mLock);
        mStreams.clear();
        mBuffers.clear();
        mRequests.clear();
        mAttempted = false;
        mRequestLogs = mResultLogs = mHandleLogs = 0;
        char value[PROP_VALUE_MAX]{};
        const bool hasProperty = __system_property_get("vendor.camera.pdx217.capture_tp10", value) > 0;
        mConvert = hasProperty && strcmp(value, "2") == 0;
        mEnabled = hasProperty && (mConvert || strcmp(value, "1") == 0);

        for (const auto& out : result) {
            for (const auto& in : request.streams) {
                if (out.id != in.id) continue;
                ALOGI("TP10 probe config stream=%d %dx%d requested=0x%x actual=0x%x dataspace=0x%x",
                      in.id, in.width, in.height, static_cast<unsigned>(in.format),
                      static_cast<unsigned>(out.overrideFormat),
                      static_cast<unsigned>(out.overrideDataSpace));
                if (!mEnabled || static_cast<int32_t>(in.streamType) != 0 ||
                    in.width <= 0 || in.height <= 0 || in.width > 8192 ||
                    in.height > 8192 || (in.width & 1) || (in.height & 1)) continue;
                if (static_cast<uint32_t>(out.overrideFormat) == kTp10 &&
                    (static_cast<uint32_t>(out.overrideDataSpace) == kHlg ||
                     static_cast<uint32_t>(in.dataSpace) == kHlg)) {
                    mStreams.emplace(in.id, Dimensions{in.width, in.height});
                }
            }
        }

        if (mEnabled) ALOGI("TP10 probe armed: eligible streams=%zu runtime=%d", mStreams.size(), mConvert);
    }

    void forget(const std::vector<ad::BufferCache>& caches) {
        std::lock_guard lock(mLock);
        for (const auto& c : caches)
            mBuffers.erase({c.streamId, static_cast<uint64_t>(c.bufferId)});
    }

    void remember(const ad::StreamBuffer& buffer) {
        std::lock_guard lock(mLock);
        if (!mEnabled || mAttempted) return;
        if (mStreams.find(buffer.streamId) == mStreams.end()) return;
        if (mRequestLogs++ < 16)
            ALOGI("TP10 probe HAL buffer stream=%d id=%llu fds=%zu ints=%zu",
                  buffer.streamId, static_cast<unsigned long long>(buffer.bufferId),
                  buffer.buffer.fds.size(), buffer.buffer.ints.size());
        (void)rememberLocked(buffer);
    }

    void rememberRequest(uint32_t frame, const ad::StreamBuffer& buffer) {
        std::lock_guard lock(mLock);
        if (!mEnabled || mAttempted) return;
        if (mStreams.find(buffer.streamId) == mStreams.end()) return;
        if (mRequestLogs++ < 16)
            ALOGI("TP10 probe request frame=%u stream=%d id=%llu fds=%zu ints=%zu",
                  frame, buffer.streamId, static_cast<unsigned long long>(buffer.bufferId),
                  buffer.buffer.fds.size(), buffer.buffer.ints.size());

        auto cached = rememberLocked(buffer);
        if (!cached) return;

        // Track the specific non-buffer-managed request as well as the HAL cache ID.
        if (mRequests.size() >= 128) mRequests.erase(mRequests.begin());
        mRequests[{buffer.streamId, frame}] = Pending{
            static_cast<uint64_t>(buffer.bufferId), std::move(cached)};
    }

    void onResult(const hd::StreamBuffer& result, const ad::StreamBuffer& translated,
                  uint32_t frame) {
        std::shared_ptr<Cached> buffer;
        bool convert = false;
        {
            std::lock_guard lock(mLock);
            if (!mEnabled || mAttempted) return;
            if (mStreams.find(result.streamId) == mStreams.end()) return;

            auto pending = mRequests.find({result.streamId, frame});
            auto cached = mBuffers.find({result.streamId, result.bufferId});
            const bool hasPending = pending != mRequests.end();
            const bool hasCached = cached != mBuffers.end();
            if (mResultLogs++ < 24) {
                ALOGI("TP10 probe result frame=%u stream=%d id=%llu status=%u "
                      "fds=%zu ints=%zu frameMatch=%d cacheMatch=%d pendingId=%llu",
                      frame, result.streamId, static_cast<unsigned long long>(result.bufferId),
                      static_cast<unsigned>(result.status), translated.buffer.fds.size(),
                      translated.buffer.ints.size(), hasPending, hasCached,
                      hasPending ? static_cast<unsigned long long>(pending->second.id) : 0ULL);
            }

            if (result.status == hd::BufferStatus::OK) {
                if (!translated.buffer.fds.empty()) {
                    // A returned native handle refers directly to this result.
                    buffer = validateHandleLocked(translated);
                } else if (hasPending) {
                    // Older HALs may omit the ID in a result for a framework-supplied buffer.
                    if (result.bufferId == 0 || pending->second.id == result.bufferId) {
                        buffer = pending->second.buffer;
                    } else if (mResultLogs <= 24) {
                        ALOGW("TP10 probe skipped conflicting frame/buffer ID");
                    }
                } else if (result.bufferId != 0 && hasCached) {
                    // HAL-managed buffers have no per-frame request handle.
                    buffer = cached->second;
                }
            }

            if (hasPending) mRequests.erase(pending);
            if (!buffer) return;
            mAttempted = true;
            convert = mConvert && !mRuntimeClaimed;
            if (convert) mRuntimeClaimed = true;
            mRequests.clear();
            mBuffers.clear();
        }

        // Never read pixels before the HAL release fence signals.
        const auto* fence = result.releaseFence.getNativeHandle();
        if (fence && fence->numFds != 0) {
            if (fence->numFds != 1 || fence->data[0] < 0) {
                ALOGW("TP10 probe skipped invalid fence");
                return;
            }
            pollfd p{fence->data[0], POLLIN, 0};
            if (poll(&p, 1, 150) != 1 || !(p.revents & POLLIN) ||
                (p.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                ALOGW("TP10 probe skipped unsignalled release fence");
                return;
            }
        }

        auto* pixels = mmap(nullptr, buffer->size, PROT_READ, MAP_SHARED, buffer->fd, 0);
        if (pixels == MAP_FAILED) {
            ALOGW("TP10 probe mmap failed: %d", errno);
            return;
        }
        dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ};
        if (ioctl(buffer->fd, DMA_BUF_IOCTL_SYNC, &sync) != 0) {
            ALOGW("TP10 probe DMA sync start failed: %d", errno);
            munmap(pixels, buffer->size);
            return;
        }

        std::unique_ptr<RuntimeJob> job;
        if (convert) {
            job.reset(new(std::nothrow) RuntimeJob());
            if (job) {
                job->data.reset(new(std::nothrow) uint8_t[buffer->size]);
                if (job->data) {
                    memcpy(job->data.get(), pixels, buffer->size);
                    job->bytes = buffer->size;
                    job->width = buffer->dims.width;
                    job->height = buffer->dims.height;
                } else {
                    job.reset();
                }
            }
            if (!job) ALOGW("TP10 runtime snapshot allocation failed");
        }

        char path[160];
        snprintf(path, sizeof(path), "/data/vendor/camera/pdx217-probe/live-%dx%d.tp10",
                 buffer->dims.width, buffer->dims.height);
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        bool ok = fd >= 0;
        if (!ok) ALOGW("TP10 probe open failed: %d", errno);
        size_t done = 0;
        while (ok && done < buffer->size) {
            ssize_t n = write(fd, static_cast<const uint8_t*>(pixels) + done,
                              buffer->size - done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { ok = false; break; }
            done += static_cast<size_t>(n);
        }

        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
        if (ioctl(buffer->fd, DMA_BUF_IOCTL_SYNC, &sync) != 0) ok = false;
        munmap(pixels, buffer->size);

        if (fd >= 0) {
            if (close(fd) != 0) ok = false;
            if (!ok) unlink(path);
        }
        if (ok) ALOGI("TP10 probe saved %s frame=%u stream=%d bytes=%zu",
                      path, frame, result.streamId, done);
        else ALOGW("TP10 probe failed while reading camera frame");
        if (ok && job) {
            RuntimeJob* owned = job.release();
            const int rc = pthread_create(&mWorker, nullptr, runWorker, owned);
            if (rc) {
                delete owned;
                ALOGW("TP10 runtime worker creation failed: %d", rc);
            } else {
                mWorkerStarted = true;
            }
        }
    }

private:
    struct RuntimeJob {
        std::unique_ptr<uint8_t[]> data;
        size_t bytes = 0;
        uint32_t width = 0;
        uint32_t height = 0;
    };

    static void* runWorker(void* arg) {
        std::unique_ptr<RuntimeJob> job(static_cast<RuntimeJob*>(arg));
        runHdrRuntimeProbe(job->data.get(), job->bytes, job->width, job->height);
        return nullptr;
    }

    std::shared_ptr<Cached> validateHandleLocked(const ad::StreamBuffer& buffer) {
        const auto stream = mStreams.find(buffer.streamId);
        if (stream == mStreams.end()) return nullptr;
        const auto& h = buffer.buffer;

        // Accept only the verified Qualcomm private handle layout.
        if (h.fds.size() != 2 || h.ints.size() < 23 ||
            static_cast<uint32_t>(h.ints[0]) != kMagic ||
            static_cast<uint32_t>(h.ints[6]) != kTp10 ||
            h.ints[4] != stream->second.width || h.ints[5] != stream->second.height ||
            h.ints[13] <= 0) {
            if (mHandleLogs++ < 8) {
                ALOGW("TP10 probe unknown handle stream=%d fds=%zu ints=%zu",
                      buffer.streamId, h.fds.size(), h.ints.size());
                for (size_t i = 0; i < h.ints.size() && i < 26; ++i)
                    ALOGI("TP10 probe handle[%zu]=0x%08x", i,
                          static_cast<unsigned>(h.ints[i]));
            }
            return nullptr;
        }
        const auto size = static_cast<size_t>(h.ints[13]);
        const int fd = h.fds[0].get();
        struct stat st{};
        if (size > kMaxBytes || fd < 0 || fstat(fd, &st) != 0) {
            if (mHandleLogs++ < 8)
                ALOGW("TP10 probe invalid fd/size: fd=%d handle=%zu errno=%d", fd, size, errno);
            return nullptr;
        }
        off_t actual = st.st_size;
        if (actual == 0) actual = lseek(fd, 0, SEEK_END);
        if (actual != static_cast<off_t>(size)) {
            if (mHandleLogs++ < 8)
                ALOGW("TP10 probe size mismatch: handle=%zu fd=%lld",
                      size, static_cast<long long>(actual));
            return nullptr;
        }

        int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (copy < 0) {
            if (mHandleLogs++ < 8) ALOGW("TP10 probe dup failed: %d", errno);
            return nullptr;
        }
        if (mHandleLogs++ < 8)
            ALOGI("TP10 probe retained DMA-BUF stream=%d id=%llu bytes=%zu",
                  buffer.streamId, static_cast<unsigned long long>(buffer.bufferId), size);
        return std::make_shared<Cached>(copy, size, stream->second);
    }

    std::shared_ptr<Cached> rememberLocked(const ad::StreamBuffer& buffer) {
        const auto id = static_cast<uint64_t>(buffer.bufferId);
        const Key key{buffer.streamId, id};

        if (buffer.buffer.fds.empty() && buffer.buffer.ints.empty()) {
            if (!id) return nullptr;
            const auto it = mBuffers.find(key);
            return it == mBuffers.end() ? nullptr : it->second;
        }

        if (id) mBuffers.erase(key);
        auto saved = validateHandleLocked(buffer);
        if (!saved || !id) return saved;
        if (mBuffers.size() >= 64) mBuffers.erase(mBuffers.begin());
        mBuffers.emplace(key, saved);
        return saved;
    }

    std::mutex mLock;
    bool mEnabled = false;
    bool mConvert = false;
    bool mRuntimeClaimed = false;
    bool mWorkerStarted = false;
    pthread_t mWorker{};
    bool mAttempted = false;
    unsigned mRequestLogs = 0, mResultLogs = 0, mHandleLogs = 0;
    std::map<int32_t, Dimensions> mStreams;
    std::map<Key, std::shared_ptr<Cached>> mBuffers;
    std::map<Key, Pending> mRequests;
};

} // namespace pdx217::tp10probe
