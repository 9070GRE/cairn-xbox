#pragma once

#include <cstdint>

namespace cairn {

// Phase-9 lightweight performance profile of a live RuntimeSession, returned
// by RuntimeSession::perfStats() and surfaced to Android through
// nativeGetPerfStats(long[]). All values are cheap snapshots: no allocation
// and no per-step instrumentation beyond the counters the block cache and
// session already maintain.
struct PerfStats {
    std::uint64_t stepsExecuted = 0;   // guest steps (instructions + kernel HLE calls)
    std::uint64_t elapsedNs = 0;       // time spent inside RuntimeSession::step() calls
    double stepsPerSecond = 0.0;       // stepsExecuted / elapsedNs
    std::uint64_t cacheHits = 0;       // instructions served from cached decoded blocks
    std::uint64_t cacheMisses = 0;     // instructions decoded on the fly (block build / cache off)
    std::uint64_t cacheInvalidations = 0;  // blocks dropped by guest writes / reset
    std::uint32_t cachedBlocks = 0;    // blocks currently valid in the cache
    bool blockCacheEnabled = true;
    double blockCacheHitRate = 0.0;    // cacheHits / (cacheHits + cacheMisses), 0..1
    std::uint64_t lastRenderUs = 0;    // duration of the last syncFramebuffer() call (microseconds)
    std::uint64_t audioUnderruns = 0;  // silence-filled frames from the attached AudioBuffer
    std::uint64_t audioOverruns = 0;   // dropped frames from the attached AudioBuffer

    [[nodiscard]] double kips() const noexcept { return stepsPerSecond / 1000.0; }
    [[nodiscard]] double mips() const noexcept { return stepsPerSecond / 1000000.0; }
    [[nodiscard]] int hitRatePermille() const noexcept {
        const double clamped = blockCacheHitRate < 0.0 ? 0.0 : (blockCacheHitRate > 1.0 ? 1.0 : blockCacheHitRate);
        return static_cast<int>(clamped * 1000.0 + 0.5);
    }
};

}  // namespace cairn
