#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "cairn/block_cache.hpp"
#include "cairn/kernel_hle.hpp"
#include "cairn/loader.hpp"
#include "cairn/mcpx_apu.hpp"
#include "cairn/nv2a.hpp"
#include "cairn/nv2a_pgraph.hpp"
#include "cairn/perf.hpp"
#include "cairn/reader.hpp"
#include "cairn/x86.hpp"

namespace cairn {

class Framebuffer;
class InputState;
class AudioBuffer;

inline constexpr std::uint64_t kDefaultMaxSteps = 2000000ULL;
inline constexpr std::uint64_t kHardMaxSteps = 50000000ULL;

// Lock-free snapshot of an in-progress run, polled by the Android render loop
// so the status frame can show live steps/EIP/EAX while nativeRunFd works.
struct RunProgress {
    std::atomic<bool> running{false};
    std::atomic<std::uint64_t> steps{0};
    std::atomic<std::uint32_t> eip{0};
    std::atomic<std::uint32_t> eax{0};
};

struct RunResult {
    bool ok = false;      // image loaded (execution may still stop abnormally)
    bool loaded = false;
    bool halted = false;  // clean stop: HLT, HalReturnToFirmware, or RET to host
    std::string format;   // "XBE", "XISO", or "ERR"
    std::string displayName;
    std::string title;
    std::string titleId;
    std::string exitReason = "error";
    std::uint64_t steps = 0;
    std::uint64_t maxSteps = 0;
    std::uint32_t eip = 0;
    std::uint32_t eax = 0;
    std::uint32_t entryPoint = 0;
    std::uint32_t initialEsp = 0;
    std::uint32_t finalEsp = 0;
    std::uint32_t sectionsLoaded = 0;
    std::uint32_t kernelImports = 0;
    std::uint32_t kernelCalls = 0;
    std::uint32_t heapBase = 0;
    std::uint32_t heapLimit = 0;
    std::uint32_t logsDropped = 0;
    bool vfsMounted = false;      // D:\ mounted from the .xiso image (phase 6)
    std::uint32_t vfsFileCount = 0;
    std::string error;
    std::vector<std::string> logs;
};

// Auto-detects .xbe vs .xiso/.iso, loads the image into a fresh 64 MiB guest
// RAM, runs the phase-2 interpreter with the minimal HLE kernel up to maxSteps,
// and returns a self-contained result. Never throws: failures become LoadError.
[[nodiscard]] RunResult runFromReader(const ByteReader& reader,
                                      const std::string& displayName,
                                      std::uint64_t maxSteps = kDefaultMaxSteps,
                                      RunProgress* progress = nullptr);

// Dependency-free JSON serialization (manually escaped) for the JNI bridge.
[[nodiscard]] std::string toJson(const RunResult& result);

// Human-readable summary for the desktop CLI.
[[nodiscard]] std::string toText(const RunResult& result);

// Phase-4 live execution session. Unlike the batch-oriented runFromReader(),
// a RuntimeSession stays alive across many small step() calls so the Android
// player can interleave CPU execution with rendering at frame rate, read live
// input through the XID HLE hook, and receive guest framebuffer output.
//
// Threading: step() may run on a worker thread while stop() is called from
// another thread. stop() sets an atomic flag; if a step() call is in flight
// the stepping thread finishes with ExitReason::Stopped, otherwise stop()
// finalizes the session immediately. Attach InputState / Framebuffer before
// or after start(); both stay owned by the caller.
class RuntimeSession final {
public:
    RuntimeSession();
    ~RuntimeSession();
    RuntimeSession(const RuntimeSession&) = delete;
    RuntimeSession& operator=(const RuntimeSession&) = delete;

    // Loads an .xbe or .xiso/.iso image into fresh 64 MiB guest RAM and
    // prepares the x86 CPU, HLE kernel, and session state. Returns false and
    // fills *error (when provided) on a load failure.
    [[nodiscard]] bool start(const ByteReader& reader,
                             const std::string& displayName,
                             std::string* error = nullptr);
    // Alias kept for callers that treat .xbe/.xiso inputs uniformly.
    [[nodiscard]] bool startImage(const ByteReader& reader,
                                  const std::string& displayName,
                                  std::string* error = nullptr);
    // Same as start(), but takes ownership of the reader so guest file I/O on
    // D:\ can keep reading the mounted .xiso after start() returns (needed by
    // the Android JNI bridge, whose FdReader wraps a descriptor that Java may
    // close immediately). The session keeps the reader alive until it is
    // restarted or destroyed.
    [[nodiscard]] bool startOwned(std::unique_ptr<ByteReader> reader,
                                  const std::string& displayName,
                                  std::string* error = nullptr);

    // Phase-6 virtual file system of the current session: D:\ (.xiso, read-only)
    // plus the in-memory T:\ and U:\ stores.
    [[nodiscard]] VirtualFileSystem& vfs();
    [[nodiscard]] const VirtualFileSystem& vfs() const;

    // Wires live XID input reads and guest framebuffer output to the session.
    // attachFramebuffer() also connects the NV2A 2D output: syncFramebuffer()
    // copies the latest PCRTC_START guest frame into this Framebuffer.
    void attachInput(InputState* input);
    void attachFramebuffer(Framebuffer* framebuffer);
    // Phase-8 audio: wires the CAIRNX audio HLE hooks (CairnAudioSubmit 403,
    // CairnAudioTone 404) to a caller-owned 48 kHz stereo AudioBuffer.
    void attachAudio(AudioBuffer* audio);
    // Phase 22: advances the AC'97 PCM Out bus-master DMA by up to `maxFrames`
    // 48 kHz stereo frames into the attached AudioBuffer (same engine the
    // virtual-blank pump drives; the Android AudioTrack consumer calls this
    // through nativeReadAudio so real-time consumption paces the DMA on
    // device). Returns frames stored; 0 when no session/audio is attached or
    // the PCM Out bus master is not running.
    std::size_t pumpAc97Audio(std::size_t maxFrames);

    // Render-time NV2A flush (call at ~30 fps, never per guest step).
    // Phase 7: queued PGRAPH pushbuffers are decoded and rasterised first; if
    // the PGRAPH has produced a 3D frame, that surface is presented into the
    // attached Framebuffer (guest output becomes active). Otherwise the phase-5
    // 2D guest framebuffer selected by PCRTC_START is copied from guest RAM.
    // Returns false when no Framebuffer is attached or nothing is enabled.
    [[nodiscard]] bool syncFramebuffer();

    // --- Phase-17 GLES 3.0 GPU 3D draw-call offload -------------------------
    // Enables/disables drawlist capture + CPU-rasteriser skip on the session's
    // Nv2aPgraph (Android sets this only while the GLES 3.0 presenter and its
    // GlesPgraphRenderer are ready, and turns it off on any GPU failure or
    // when the software presenter is selected). Disabling restores the
    // authoritative CPU rasteriser path for subsequent frames.
    void setGpuDrawOffload(bool enabled);
    [[nodiscard]] bool gpuDrawOffloadEnabled() const noexcept;
    // Executes the queued PGRAPH pushbuffers into the frame drawlist (without
    // CPU rasterisation when offload is enabled), serialises the drawlist into
    // `out` (little-endian "CGD1" stream) and resets it for the next frame.
    // Returns bytes written (> 0), 0 when no PGRAPH command was captured
    // (e.g. a 2D-only title), or a negative GpuDrawPullResult code (see
    // nv2a_pgraph.hpp):
    //   -2 overflow (transient: partial list dropped, offload stays armed),
    //   -3 bufsize  (transient: frame list kept; grow the buffer and retry),
    //   -4 readback, -5 combiner, -6 texture, -7 prim (fatal: offload disabled),
    //   -1 off      (offload not armed / invalid arguments).
    // nv2aGpuDrawPullReason(code) gives the short log reason string
    // (overflow / bufsize / readback / combiner / texture / prim / off).
    int renderGpuDrawList(std::byte* out, std::size_t capacity);

    // NV2A 2D register state / MMIO device attached to this session's guest
    // memory bus (0xFD000000..0xFDFFFFFF).
    [[nodiscard]] Nv2a2D& nv2a();
    [[nodiscard]] const Nv2a2D& nv2a() const;

    // Phase-7 NV2A PGRAPH 3D device (pushbuffer decoder, NV097 state and
    // software rasteriser) attached to the session's Nv2a2D MMIO device.
    [[nodiscard]] Nv2aPgraph& pgraph();
    [[nodiscard]] const Nv2aPgraph& pgraph() const;

    // Phase-21 MCPX APU / AC'97 (ACI) MMIO register device attached to the
    // session's guest memory bus (0xFE800000..0xFE87FFFF and
    // 0xFEC00000..0xFEC00FFF). Reset on every start().
    [[nodiscard]] McpxApu& apu();
    [[nodiscard]] const McpxApu& apu() const;

    // Phase-9 x86 basic-block decode cache: on/off toggle (persisted by the
    // quick-menu setting and used by the OFF-vs-ON benchmark), the cache
    // itself (hit/miss/invalidation counters) and a lightweight perf snapshot
    // (steps/s, cache hit rate, last render time, audio underruns).
    // The switch can be flipped while the session is running.
    void setBlockCacheEnabled(bool enabled);
    [[nodiscard]] bool blockCacheEnabled() const;
    [[nodiscard]] BasicBlockCache& blockCache();
    [[nodiscard]] const BasicBlockCache& blockCache() const;
    [[nodiscard]] PerfStats perfStats() const;

    // Advances up to maxSteps guest steps (kernel trampolines count as one
    // step, exactly like runFromReader). Returns true while still running.
    // Phase 21: when a non-null yield flag is set while stepping, step()
    // returns early (once every 64 guest steps) without stopping the session
    // so a render thread waiting for the session lock is served within
    // microseconds instead of one full step batch. The flag is not owned.
    [[nodiscard]] bool step(std::uint32_t maxSteps);
    void setStepYieldFlag(std::atomic<bool>* flag) noexcept;

    // Requests a stop; safe to call from another thread.
    void stop();

    [[nodiscard]] bool isRunning() const;
    [[nodiscard]] const RunProgress& progress() const;
    [[nodiscard]] const RunResult& result() const;
    [[nodiscard]] const std::vector<std::string>& logs() const;

    // Returns DbgPrint/[HLE]/[XID]/[FB] lines appended since the last drain.
    [[nodiscard]] std::vector<std::string> drainNewLogs();

    // --- Phase 10: save states and persistent save support -----------------
    //
    // saveState()/loadState() serialize and restore the complete guest state
    // (CPU registers, sparse guest RAM, NV2A 2D registers, HLE heap/events,
    // VFS T:/U: files and handles, CRC-32; see cairn/savestate.hpp). Both take
    // the session step lock, so they are safe to call from the UI thread while
    // another thread is stepping. loadState() rejects an invalid or foreign
    // snapshot without changing the session and re-arms the session for
    // stepping after a successful restore.
    [[nodiscard]] bool saveState(std::vector<std::uint8_t>& outBytes, std::string* error = nullptr);
    [[nodiscard]] bool loadState(std::span<const std::uint8_t> bytes, std::string* error = nullptr);

    // Raw accessors used by cairn/savestate.hpp and host tests. Valid after a
    // successful start() (isLoaded() is true); cpu()/memory()/kernel() are
    // live references into the session.
    [[nodiscard]] bool isLoaded() const noexcept;
    [[nodiscard]] CpuState& cpu() noexcept;
    [[nodiscard]] const CpuState& cpu() const noexcept;
    [[nodiscard]] GuestMemory& memory() noexcept;
    [[nodiscard]] const GuestMemory& memory() const noexcept;
    [[nodiscard]] KernelHle& kernel() noexcept;
    [[nodiscard]] const KernelHle& kernel() const noexcept;
    [[nodiscard]] std::uint64_t executedSteps() const noexcept;
    void setExecutedSteps(std::uint64_t steps) noexcept;
    // Called by cairn::loadState after a successful restore: marks the session
    // running again (stop flag cleared, exit result cleared, progress updated)
    // so the restored CPU state can be stepped. No lock is taken; the member
    // loadState() holds the session lock and single-threaded tests call the
    // free function directly.
    void notifyStateLoaded(std::uint64_t restoredSteps) noexcept;

private:
    [[nodiscard]] bool startFromReader(const ByteReader& reader,
                                       const std::string& displayName,
                                       std::string* error);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace cairn
