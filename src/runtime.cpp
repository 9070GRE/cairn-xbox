#include "cairn/runtime.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "cairn/savestate.hpp"
#include "cairn/xbe.hpp"

namespace cairn {

namespace {

constexpr std::size_t kMaxLogLines = 256;
// Phase 15: the live session log is a ring that keeps the newest 400 lines
// (older lines are evicted) so a long run can neither grow the log without
// bound nor bury the tail under repeated GPU IRQ/DPC noise.
constexpr std::size_t kSessionMaxLogLines = 400;
// Phase-14 virtual vblank period in guest instruction steps (one simulated
// 60 Hz frame every 500k interpreted instructions).
constexpr std::uint64_t kVblankStepPeriod = 500000ULL;

std::string hex32(std::uint32_t value) {
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "0x%08X", static_cast<unsigned int>(value));
    return std::string(buffer);
}

void appendEscaped(std::string& out, const std::string& value) {
    out.push_back('"');
    for (const char raw : value) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char esc[8] = {};
                    std::snprintf(esc, sizeof(esc), "\\u%04X", static_cast<unsigned int>(c));
                    out += esc;
                } else {
                    out.push_back(raw);
                }
                break;
        }
    }
    out.push_back('"');
}

}  // namespace

RunResult runFromReader(const ByteReader& reader,
                        const std::string& displayName,
                        std::uint64_t maxSteps,
                        RunProgress* progress) {
    RunResult result;
    result.displayName = displayName;
    if (maxSteps == 0) {
        maxSteps = kDefaultMaxSteps;
    }
    if (maxSteps > kHardMaxSteps) {
        maxSteps = kHardMaxSteps;
    }
    result.maxSteps = maxSteps;
    result.format = "ERR";
    if (progress != nullptr) {
        progress->steps.store(0);
        progress->eip.store(0);
        progress->eax.store(0);
        progress->running.store(true);
    }
    struct ProgressFinish {
        RunProgress* progress;
        ~ProgressFinish() {
            if (progress != nullptr) {
                progress->running.store(false);
            }
        }
    } progressFinish{progress};

    try {
        // Phase-9 basic-block cache (declared first so it outlives the guest
        // RAM / interpreter that point at it). Batch runs get the same cache
        // as live sessions, so the CLI benefits from decoded blocks too.
        BasicBlockCache blockCache;
        GuestMemory memory(kGuestRamSize);
        // Attach the minimal NV2A 2D MMIO device so batch runs (CLI / nativeRunFd)
        // accept the same 0xFD000000..0xFDFFFFFF register accesses as the live
        // RuntimeSession. There is no host framebuffer here, so nothing is blitted.
        // Phase 7: a local PGRAPH device accepts CAIRNX pushbuffer submissions
        // (validated and queued); batch runs never call syncFramebuffer(), so
        // queued buffers are simply not rendered.
        Nv2a2D nv2a(static_cast<std::size_t>(kGuestRamSize));
        Nv2aPgraph pgraph(static_cast<std::size_t>(kGuestRamSize));
        McpxApu apu;
        nv2a.attachPgraph(&pgraph);
        memory.attachNv2a(&nv2a);
        memory.attachApu(&apu);
        memory.attachBlockCache(&blockCache);
        LoadedImage image;
        std::string loadError;
        if (!loadXbeImage(reader, displayName, memory, image, loadError)) {
            result.ok = false;
            result.loaded = false;
            result.halted = false;
            result.format = image.format.empty() ? "ERR" : image.format;
            result.exitReason = exitReasonToString(ExitReason::LoadError);
            result.error = loadError;
            return result;
        }

        result.ok = true;
        result.loaded = true;
        result.format = image.format.empty() ? "XBE" : image.format;
        result.title = image.info.titleName;
        result.titleId = image.info.hasTitleId ? formatTitleId(image.info.titleId) : std::string();
        result.entryPoint = image.entryPoint;
        result.initialEsp = image.initialEsp;
        result.sectionsLoaded = static_cast<std::uint32_t>(image.info.sections.size());
        result.kernelImports = static_cast<std::uint32_t>(image.kernelImports.size());
        result.heapBase = image.heapBase;
        result.heapLimit = image.heapLimit;

        // Phase-6 VFS: mount D:\ from the .xiso image (T:\/U:\ are always
        // present in memory). The reader stays alive for the whole run.
        VirtualFileSystem vfs;
        if (image.fromXiso) {
            std::string vfsError;
            (void)vfs.mountDiscImage(reader, &vfsError);
        }
        result.vfsMounted = vfs.discMounted();
        result.vfsFileCount = static_cast<std::uint32_t>(vfs.discFileCount());

        CpuState cpu;
        cpu.eip = image.entryPoint;
        cpu.esp = image.initialEsp;
        cpu.eflags = 0x00000202U;  // reserved bit + IF; DF/CF/PF/ZF/SF/OF clear
        cpu.stackLow = image.stackBottom;
        cpu.stackHigh = image.stackTop;

        KernelHle hle(memory, cpu, image.heapBase, image.heapLimit, kMaxLogLines);
        hle.attachVfs(&vfs);
        CpuLimits limits;
        limits.stackLow = image.stackBottom;
        limits.stackHigh = image.stackTop;
        limits.hasStackBounds = true;
        X86Interpreter interpreter(memory, cpu, limits);
        interpreter.attachBlockCache(&blockCache);

        ExitReason reason = ExitReason::None;
        std::string error;
        std::uint64_t steps = 0;
        std::uint64_t nextVblankStep = kVblankStepPeriod;
        while (true) {
            if (progress != nullptr && (steps & 511ULL) == 0ULL) {
                progress->steps.store(steps);
                progress->eip.store(cpu.eip);
                progress->eax.store(cpu.eax);
            }
            // Phase-14: periodic vblank + GPU interrupt delivery.
            if (steps >= nextVblankStep) {
                nextVblankStep += kVblankStepPeriod;
                nv2a.triggerVblank();
                // Phase 22: synthetic APU frame clock + AC'97 PCM Out DMA pump
                // (no host AudioBuffer on the batch path; frames are discarded).
                apu.onVblank();
                apu.pumpPcmOut(memory, nullptr, McpxApu::kPcmOutFramesPerVblank);
            }
            if (hle.hasPendingInterrupt() && hle.deliverPendingInterrupt()) {
                ++steps;
                if (progress != nullptr) {
                    progress->steps.store(steps);
                }
                continue;
            }
            if (cpu.eip == kHostExitAddress) {
                // Phase 13: the entry thread may have returned while a created
                // guest thread (nxdk runs main() on a new thread) still runs.
                if (hle.handleThreadReturnAtSentinel()) {
                    continue;
                }
                reason = ExitReason::ReturnedFromEntry;
                break;
            }
            if (steps >= maxSteps) {
                reason = ExitReason::StepLimit;
                error = "step limit reached (" + std::to_string(maxSteps) + " steps)";
                break;
            }
            std::uint32_t ordinal = 0;
            if (KernelHle::isTrampolineAddress(cpu.eip, ordinal)) {
                const KernelHle::DispatchResult dispatch = hle.dispatch(ordinal);
                ++steps;
                if (dispatch.exit != ExitReason::None) {
                    reason = dispatch.exit;
                    error = dispatch.error;
                    break;
                }
                if (dispatch.idle) {
                    nv2a.triggerVblank();
                    if (hle.hasPendingInterrupt() && hle.deliverPendingInterrupt()) {
                        continue;
                    }
                    reason = ExitReason::Halted;
                    error = "all guest threads blocked";
                    break;
                }
                continue;
            }
            std::string stepError;
            const ExitReason stepResult = interpreter.step(stepError);
            ++steps;
            if (stepResult != ExitReason::None) {
                reason = stepResult;
                error = stepError;
                break;
            }
        }

        result.steps = steps;
        result.eip = cpu.eip;
        result.eax = cpu.eax;
        if (progress != nullptr) {
            progress->steps.store(steps);
            progress->eip.store(cpu.eip);
            progress->eax.store(cpu.eax);
        }
        result.finalEsp = cpu.esp;
        result.kernelCalls = static_cast<std::uint32_t>(hle.kernelCalls());
        result.exitReason = exitReasonToString(reason);
        result.halted = (reason == ExitReason::Halted || reason == ExitReason::ReturnedFromEntry);
        result.error = error;
        result.logs = hle.logs();
        result.logsDropped = hle.droppedLogs();
        return result;
    } catch (const std::exception& ex) {
        result.ok = false;
        result.loaded = false;
        result.halted = false;
        result.exitReason = exitReasonToString(ExitReason::LoadError);
        result.error = std::string("runtime error: ") + ex.what();
        return result;
    } catch (...) {
        result.ok = false;
        result.loaded = false;
        result.halted = false;
        result.exitReason = exitReasonToString(ExitReason::LoadError);
        result.error = "runtime error: unknown exception";
        return result;
    }
}

std::string toJson(const RunResult& result) {
    std::string json;
    json.reserve(2048);
    json.push_back('{');
    bool first = true;
    auto separator = [&json, &first]() {
        if (!first) {
            json.push_back(',');
        }
        first = false;
    };
    auto stringField = [&](const char* key, const std::string& value) {
        separator();
        json.push_back('"');
        json += key;
        json += "\":";
        appendEscaped(json, value);
    };
    auto numberField = [&](const char* key, std::uint64_t value) {
        separator();
        json.push_back('"');
        json += key;
        json += "\":";
        json += std::to_string(value);
    };
    auto boolField = [&](const char* key, bool value) {
        separator();
        json.push_back('"');
        json += key;
        json += "\":";
        json += value ? "true" : "false";
    };

    boolField("ok", result.ok);
    boolField("loaded", result.loaded);
    boolField("halted", result.halted);
    stringField("format", result.format);
    stringField("displayName", result.displayName);
    stringField("title", result.title);
    stringField("titleId", result.titleId);
    stringField("exitReason", result.exitReason);
    numberField("steps", result.steps);
    numberField("maxSteps", result.maxSteps);
    numberField("eip", result.eip);
    numberField("eax", result.eax);
    numberField("entryPoint", result.entryPoint);
    numberField("initialEsp", result.initialEsp);
    numberField("finalEsp", result.finalEsp);
    numberField("sectionsLoaded", result.sectionsLoaded);
    numberField("kernelImports", result.kernelImports);
    numberField("kernelCalls", result.kernelCalls);
    numberField("heapBase", result.heapBase);
    numberField("heapLimit", result.heapLimit);
    numberField("logsDropped", result.logsDropped);
    boolField("vfsMounted", result.vfsMounted);
    numberField("vfsFileCount", result.vfsFileCount);
    stringField("error", result.error);

    separator();
    json += "\"logs\":[";
    for (std::size_t i = 0; i < result.logs.size(); ++i) {
        if (i > 0) {
            json.push_back(',');
        }
        appendEscaped(json, result.logs[i]);
    }
    json.push_back(']');
    json.push_back('}');
    return json;
}

std::string toText(const RunResult& result) {
    std::string out;
    auto line = [&out](const std::string& text) {
        out += text;
        out.push_back('\n');
    };
    line("File: " + result.displayName);
    line("Format: " + (result.format.empty() ? std::string("ERR") : result.format));
    if (!result.title.empty()) {
        line("Title: " + result.title);
    }
    if (!result.titleId.empty()) {
        line("Title ID: " + result.titleId);
    }
    line(std::string("Loaded: ") + (result.loaded ? "yes" : "no"));
    line("Exit reason: " + result.exitReason);
    line("Steps: " + std::to_string(result.steps) + " / " + std::to_string(result.maxSteps));
    line("EIP: " + hex32(result.eip));
    line("EAX: " + hex32(result.eax) + " (" + std::to_string(result.eax) + ")");
    if (result.loaded) {
        line("Entry point: " + hex32(result.entryPoint));
        line("ESP: " + hex32(result.initialEsp) + " -> " + hex32(result.finalEsp));
        line("Sections: " + std::to_string(result.sectionsLoaded));
        line("Kernel imports: " + std::to_string(result.kernelImports));
        line("Kernel calls: " + std::to_string(result.kernelCalls));
        line(std::string("VFS: ") + (result.vfsMounted
                                          ? "D:\\ mounted (" + std::to_string(result.vfsFileCount) +
                                                " files), T:\\/U:\\ in-memory"
                                          : std::string("T:\\/U:\\ in-memory (D:\\ not mounted)")));
    }
    if (!result.error.empty()) {
        line("Error: " + result.error);
    }
    if (!result.logs.empty() || result.logsDropped > 0) {
        line("--- Logs (" + std::to_string(result.logs.size()) + ") ---");
        for (const std::string& entry : result.logs) {
            line(entry);
        }
        if (result.logsDropped > 0) {
            line("... " + std::to_string(result.logsDropped) + " log lines dropped");
        }
    }
    return out;
}

// --- Phase-4 live RuntimeSession -----------------------------------------

struct RuntimeSession::Impl {
    // Declared first so the block cache outlives the guest RAM and interpreter
    // that hold non-owning pointers to it.
    BasicBlockCache blockCache;
    bool blockCacheEnabled = true;
    std::unique_ptr<GuestMemory> memory;
    Nv2a2D nv2a;
    Nv2aPgraph pgraph;
    McpxApu apu;
    std::atomic<bool>* stepYieldFlag = nullptr;  // phase 21 (not owned)
    LoadedImage image;
    CpuState cpu;
    std::unique_ptr<ByteReader> ownedReader;  // declared before vfs so vfs is destroyed first
    std::unique_ptr<VirtualFileSystem> vfs;
    std::unique_ptr<KernelHle> hle;
    std::unique_ptr<X86Interpreter> interpreter;
    RunProgress progress;
    RunResult result;
    std::atomic<bool> running{false};
    std::atomic<bool> stopRequested{false};
    std::mutex stepMutex;
    std::uint64_t steps = 0;
    std::uint64_t nextVblankStep = kVblankStepPeriod;
    std::uint64_t busyNs = 0;       // time spent inside step() calls (perf stats)
    std::uint64_t lastRenderUs = 0;  // last syncFramebuffer() duration
    std::size_t drainedLogs = 0;
    // Phase 20: last CairnFramePresent count seen by step(); a change is an
    // explicit frame boundary for the completed-frame gate.
    std::uint32_t lastFramePresents = 0;
    InputState* input = nullptr;
    Framebuffer* framebuffer = nullptr;
    AudioBuffer* audio = nullptr;
    bool loaded = false;

    void finalize(ExitReason reason, const std::string& error) {
        running.store(false);
        result.steps = steps;
        result.eip = cpu.eip;
        result.eax = cpu.eax;
        result.finalEsp = cpu.esp;
        result.kernelCalls =
            hle ? static_cast<std::uint32_t>(hle->kernelCalls()) : 0U;
        result.exitReason = exitReasonToString(reason);
        result.halted =
            (reason == ExitReason::Halted || reason == ExitReason::ReturnedFromEntry);
        result.error = error;
        if (hle) {
            hle->flushRepeatLogSummary();  // phase 15: emit the tail summary
            hle->flushHotLogSummaries();  // phase 21: fold the tail hot-log counts
            result.logs = hle->logs();
            result.logsDropped = hle->droppedLogs();
        }
        // Phase 10: flush persisted T:/U: saves when the session stops.
        if (vfs) {
            vfs->flushSaves();
        }
        progress.steps.store(result.steps);
        progress.eip.store(result.eip);
        progress.eax.store(result.eax);
        progress.running.store(false);
    }
};

RuntimeSession::RuntimeSession() : impl_(std::make_unique<Impl>()) {
    impl_->vfs = std::make_unique<VirtualFileSystem>();
}

RuntimeSession::~RuntimeSession() {
    if (impl_) {
        impl_->stopRequested.store(true);
        impl_->running.store(false);
        if (impl_->vfs) {
            impl_->vfs->flushSaves();
        }
    }
}

bool RuntimeSession::start(const ByteReader& reader,
                           const std::string& displayName,
                           std::string* error) {
    if (impl_->vfs) {
        impl_->vfs->flushSaves();
    }
    impl_->vfs.reset();
    impl_->ownedReader.reset();
    return startFromReader(reader, displayName, error);
}

bool RuntimeSession::startOwned(std::unique_ptr<ByteReader> reader,
                                const std::string& displayName,
                                std::string* error) {
    if (!reader) {
        if (error != nullptr) {
            *error = "no reader supplied";
        }
        return false;
    }
    impl_->ownedReader = std::move(reader);
    return startFromReader(*impl_->ownedReader, displayName, error);
}

VirtualFileSystem& RuntimeSession::vfs() {
    return *impl_->vfs;
}

const VirtualFileSystem& RuntimeSession::vfs() const {
    return *impl_->vfs;
}

bool RuntimeSession::startFromReader(const ByteReader& reader,
                                     const std::string& displayName,
                                     std::string* error) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (impl_->vfs) {
        impl_->vfs->flushSaves();  // persist the previous session's T:/U: changes
    }
    impl_->running.store(false);
    impl_->stopRequested.store(false);
    impl_->progress.running.store(false);
    impl_->progress.steps.store(0);
    impl_->progress.eip.store(0);
    impl_->progress.eax.store(0);
    impl_->steps = 0;
    impl_->nextVblankStep = kVblankStepPeriod;
    impl_->busyNs = 0;
    impl_->lastRenderUs = 0;
    impl_->drainedLogs = 0;
    impl_->lastFramePresents = 0;
    impl_->loaded = false;
    impl_->hle.reset();
    impl_->interpreter.reset();
    impl_->vfs = std::make_unique<VirtualFileSystem>();
    impl_->image = LoadedImage{};
    impl_->cpu = CpuState{};
    impl_->result = RunResult{};
    impl_->result.displayName = displayName;
    impl_->result.format = "ERR";

    try {
        impl_->memory = std::make_unique<GuestMemory>(kGuestRamSize);
        impl_->pgraph.reset();
        impl_->nv2a.reset();
        impl_->nv2a.attachPgraph(&impl_->pgraph);
        impl_->memory->attachNv2a(&impl_->nv2a);
        // Phase 21: fresh MCPX APU / AC'97 register device for every start.
        impl_->apu.reset();
        impl_->memory->attachApu(&impl_->apu);
        // Phase-9: fresh block cache for every session start.
        impl_->blockCache.reset();
        impl_->blockCache.setEnabled(impl_->blockCacheEnabled);
        impl_->memory->attachBlockCache(&impl_->blockCache);
        std::string loadError;
        if (!loadXbeImage(reader, displayName, *impl_->memory, impl_->image, loadError)) {
            impl_->result.ok = false;
            impl_->result.loaded = false;
            impl_->result.halted = false;
            impl_->result.format = impl_->image.format.empty() ? "ERR" : impl_->image.format;
            impl_->result.exitReason = exitReasonToString(ExitReason::LoadError);
            impl_->result.error = loadError;
            if (error != nullptr) {
                *error = loadError;
            }
            return false;
        }
        const LoadedImage& image = impl_->image;
        impl_->result.ok = true;
        impl_->result.loaded = true;
        impl_->result.format = image.format.empty() ? "XBE" : image.format;
        impl_->result.title = image.info.titleName;
        impl_->result.titleId =
            image.info.hasTitleId ? formatTitleId(image.info.titleId) : std::string();
        impl_->result.entryPoint = image.entryPoint;
        impl_->result.initialEsp = image.initialEsp;
        impl_->result.finalEsp = image.initialEsp;
        impl_->result.sectionsLoaded = static_cast<std::uint32_t>(image.info.sections.size());
        impl_->result.kernelImports = static_cast<std::uint32_t>(image.kernelImports.size());
        impl_->result.heapBase = image.heapBase;
        impl_->result.heapLimit = image.heapLimit;
        impl_->result.exitReason = exitReasonToString(ExitReason::None);

        // Phase-6 VFS: D:\ is mounted read-only from the .xiso image;
        // T:\ and U:\ are always present in memory.
        if (image.fromXiso) {
            std::string vfsError;
            (void)impl_->vfs->mountDiscImage(reader, &vfsError);
        }
        impl_->result.vfsMounted = impl_->vfs->discMounted();
        impl_->result.vfsFileCount = static_cast<std::uint32_t>(impl_->vfs->discFileCount());

        impl_->cpu.eip = image.entryPoint;
        impl_->cpu.esp = image.initialEsp;
        impl_->cpu.eflags = 0x00000202U;
        impl_->cpu.stackLow = image.stackBottom;
        impl_->cpu.stackHigh = image.stackTop;

        impl_->hle = std::make_unique<KernelHle>(*impl_->memory, impl_->cpu, image.heapBase,
                                                 image.heapLimit, kSessionMaxLogLines);
        impl_->hle->attachInput(impl_->input);
        impl_->hle->attachFramebuffer(impl_->framebuffer);
        impl_->hle->attachAudio(impl_->audio);
        impl_->hle->attachVfs(impl_->vfs.get());
        CpuLimits limits;
        limits.stackLow = image.stackBottom;
        limits.stackHigh = image.stackTop;
        limits.hasStackBounds = true;
        impl_->interpreter = std::make_unique<X86Interpreter>(*impl_->memory, impl_->cpu, limits);
        impl_->interpreter->attachBlockCache(&impl_->blockCache);
        impl_->interpreter->setBlockCacheEnabled(impl_->blockCacheEnabled);

        impl_->loaded = true;
        impl_->running.store(true);
        impl_->result.eip = impl_->cpu.eip;
        impl_->result.eax = impl_->cpu.eax;
        impl_->progress.steps.store(0);
        impl_->progress.eip.store(impl_->cpu.eip);
        impl_->progress.eax.store(impl_->cpu.eax);
        impl_->progress.running.store(true);
        return true;
    } catch (const std::exception& ex) {
        const std::string message = std::string("runtime error: ") + ex.what();
        impl_->result.ok = false;
        impl_->result.loaded = false;
        impl_->result.halted = false;
        impl_->result.exitReason = exitReasonToString(ExitReason::LoadError);
        impl_->result.error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    } catch (...) {
        const std::string message = "runtime error: unknown exception";
        impl_->result.ok = false;
        impl_->result.loaded = false;
        impl_->result.halted = false;
        impl_->result.exitReason = exitReasonToString(ExitReason::LoadError);
        impl_->result.error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    }
}

bool RuntimeSession::startImage(const ByteReader& reader,
                                const std::string& displayName,
                                std::string* error) {
    return start(reader, displayName, error);
}

void RuntimeSession::attachInput(InputState* input) {
    impl_->input = input;
    if (impl_->hle) {
        impl_->hle->attachInput(input);
    }
}

void RuntimeSession::attachFramebuffer(Framebuffer* framebuffer) {
    impl_->framebuffer = framebuffer;
    if (impl_->hle) {
        impl_->hle->attachFramebuffer(framebuffer);
    }
}

void RuntimeSession::attachAudio(AudioBuffer* audio) {
    impl_->audio = audio;
    if (impl_->hle) {
        impl_->hle->attachAudio(audio);
    }
}

std::size_t RuntimeSession::pumpAc97Audio(std::size_t maxFrames) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (!impl_->loaded || !impl_->memory || impl_->audio == nullptr) {
        return 0U;
    }
    return impl_->apu.pumpPcmOut(*impl_->memory, impl_->audio, maxFrames);
}

bool RuntimeSession::syncFramebuffer() {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (!impl_->memory || impl_->framebuffer == nullptr || !impl_->loaded) {
        return false;
    }
    const auto renderStart = std::chrono::steady_clock::now();
    struct RenderTimer {
        Impl* impl;
        std::chrono::steady_clock::time_point start;
        ~RenderTimer() {
            impl->lastRenderUs = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - start)
                    .count());
        }
    } renderTimer{impl_.get(), renderStart};
    // Phase 7: decode and rasterise every queued NV2A PGRAPH pushbuffer at
    // render rate (30 fps). A produced 3D frame is presented through the
    // attached Framebuffer (presentGuestBuffer -> guestActive, so the existing
    // VideoSettings filter / scale / interpolation chain applies to it too).
    (void)impl_->pgraph.executePending(*impl_->memory);
    // Phase 17: when the GPU drawlist path owns this frame, the CPU-side
    // scan-out copy is skipped; the caller reads the serialised drawlist via
    // renderGpuDrawList() instead.
    if (impl_->pgraph.gpuDrawOffload() && impl_->pgraph.gpuFrameCaptured()) {
        return true;
    }
    // Phase 14: when the PGRAPH rendered into a real guest surface (pbkit /
    // nxdk path), the displayed picture is whatever PCRTC_START scans out.
    if (impl_->pgraph.guestSurfaceActive() && impl_->nv2a.enabled() &&
        impl_->nv2a.flushToFramebuffer(*impl_->memory, *impl_->framebuffer)) {
        return true;
    }
    if (impl_->pgraph.hasFrame() && impl_->pgraph.presentToFramebuffer(*impl_->framebuffer)) {
        return true;
    }
    // Otherwise fall back to the phase-5 2D path selected by PCRTC_START.
    if (!impl_->nv2a.enabled()) {
        return false;
    }
    return impl_->nv2a.flushToFramebuffer(*impl_->memory, *impl_->framebuffer);
}

// --- Phase 17: GPU 3D drawlist offload ------------------------------------

void RuntimeSession::setGpuDrawOffload(bool enabled) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (impl_->memory) {
        impl_->memory->clearReadWatch();
    }
    impl_->pgraph.setGpuDrawOffload(enabled);
}

bool RuntimeSession::gpuDrawOffloadEnabled() const noexcept {
    return impl_->pgraph.gpuDrawOffload();
}

int RuntimeSession::renderGpuDrawList(std::byte* out, std::size_t capacity) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (!impl_->loaded || !impl_->memory || out == nullptr) {
        return static_cast<int>(GpuDrawPullResult::Unavailable);
    }
    if (impl_->pgraph.gpuDrawOffload()) {
        if (capacity < 20U) {
            // Phase 19 hotfix: transient bufsize. Keep the offload armed and
            // the frame list intact so the caller can grow its buffer and retry.
            return static_cast<int>(GpuDrawPullResult::BufferTooSmall);
        }
        (void)impl_->pgraph.executePending(*impl_->memory);
    }
    if (impl_->pgraph.gpuReadbackRequested()) {
        // Guest framebuffer readback: fatal for the GPU path.
        impl_->memory->clearReadWatch();
        impl_->pgraph.setGpuDrawOffload(false);
        return static_cast<int>(GpuDrawPullResult::Readback);
    }
    // Note: failGpuDrawList() (called while guest steps execute PGRAPH
    // methods directly, or inside executePending above) already cleared
    // gpuDrawOffload_, so the failure state must be checked before the
    // "offload armed" check below.
    if (impl_->pgraph.gpuDrawListFailed()) {
        const GpuDrawFailReason reason = impl_->pgraph.gpuDrawFailReason();
        if (reason == GpuDrawFailReason::Overflow) {
            // Phase 19 hotfix / Phase 20: transient overflow. The partial
            // staging list is dropped, the offload stays armed and the staging
            // tail of this dropped frame is discarded at the next frame
            // boundary (never presented as a partial frame). The last
            // completed frame stays on screen meanwhile.
            impl_->pgraph.rearmGpuDrawOffloadAfterOverflow();
            return static_cast<int>(GpuDrawPullResult::Overflow);
        }
        // Unsupported draw (combiner / texture / blend / line / point): fatal fallback.
        impl_->memory->clearReadWatch();
        impl_->pgraph.setGpuDrawOffload(false);
        return nv2aGpuDrawPullResultFor(reason);
    }
    if (!impl_->pgraph.gpuDrawOffload()) {
        return static_cast<int>(GpuDrawPullResult::Unavailable);
    }
    // Phase 20: non-flipping demos (single-buffer homebrew or synthetic demos
    // that draw once and halt without ever writing PCRTC_START): once the
    // guest is no longer running, the staged frame is the final completed
    // frame. Flip-gated guests only ever complete at their flip.
    if (!impl_->running.load() && !impl_->pgraph.gpuFlipGatingActive()) {
        impl_->pgraph.commitGpuFrame();
    }
    if (!impl_->pgraph.gpuReadyFramePending()) {
        // No completed frame since the last pull: the guest is mid-frame.
        // Return 0 so the caller keeps presenting the last completed frame
        // instead of drawing a black/partial mid-frame drawlist.
        return 0;
    }
    if (impl_->pgraph.gpuReadyFrameSerializedSize() > capacity) {
        // Phase 19 hotfix: transient bufsize. Keep the ready frame so the
        // caller can grow its direct ByteBuffer and retry this same frame.
        return static_cast<int>(GpuDrawPullResult::BufferTooSmall);
    }
    const std::size_t written = impl_->pgraph.serializeGpuReadyFrame(out, capacity);
    if (written == 0U) {
        return static_cast<int>(GpuDrawPullResult::BufferTooSmall);
    }
    impl_->pgraph.clearGpuReadyFrame();
    impl_->pgraph.clearGpuReadbackFlag();
    return static_cast<int>(written);
}

Nv2a2D& RuntimeSession::nv2a() {
    return impl_->nv2a;
}

const Nv2a2D& RuntimeSession::nv2a() const {
    return impl_->nv2a;
}

Nv2aPgraph& RuntimeSession::pgraph() {
    return impl_->pgraph;
}

const Nv2aPgraph& RuntimeSession::pgraph() const {
    return impl_->pgraph;
}

McpxApu& RuntimeSession::apu() {
    return impl_->apu;
}

const McpxApu& RuntimeSession::apu() const {
    return impl_->apu;
}

void RuntimeSession::setStepYieldFlag(std::atomic<bool>* flag) noexcept {
    impl_->stepYieldFlag = flag;
}

void RuntimeSession::setBlockCacheEnabled(bool enabled) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    impl_->blockCacheEnabled = enabled;
    impl_->blockCache.setEnabled(enabled);
    if (impl_->interpreter) {
        impl_->interpreter->setBlockCacheEnabled(enabled);
    }
}

bool RuntimeSession::blockCacheEnabled() const {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    return impl_->blockCacheEnabled;
}

BasicBlockCache& RuntimeSession::blockCache() {
    return impl_->blockCache;
}

const BasicBlockCache& RuntimeSession::blockCache() const {
    return impl_->blockCache;
}

PerfStats RuntimeSession::perfStats() const {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    PerfStats stats;
    stats.stepsExecuted = impl_->steps;
    stats.elapsedNs = impl_->busyNs;
    stats.stepsPerSecond = impl_->busyNs > 0
                               ? static_cast<double>(impl_->steps) * 1.0e9 /
                                     static_cast<double>(impl_->busyNs)
                               : 0.0;
    stats.cacheHits = impl_->blockCache.hits();
    stats.cacheMisses = impl_->blockCache.misses();
    stats.cacheInvalidations = impl_->blockCache.invalidations();
    stats.cachedBlocks = impl_->blockCache.cachedBlocks();
    stats.blockCacheEnabled = impl_->blockCacheEnabled;
    stats.blockCacheHitRate = impl_->blockCache.hitRate();
    stats.lastRenderUs = impl_->lastRenderUs;
    if (impl_->audio != nullptr) {
        stats.audioUnderruns = impl_->audio->underrunFrames();
        stats.audioOverruns = impl_->audio->overrunFrames();
    }
    return stats;
}

bool RuntimeSession::step(std::uint32_t maxSteps) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (!impl_->running.load() || !impl_->loaded) {
        return false;
    }
    if (maxSteps == 0) {
        maxSteps = 1;
    }
    const auto stepStart = std::chrono::steady_clock::now();
    ExitReason reason = ExitReason::None;
    std::string error;
    std::uint32_t executed = 0;
    while (executed < maxSteps) {
        if (impl_->stopRequested.load()) {
            reason = ExitReason::Stopped;
            error.clear();
            break;
        }
        // Phase 21: cooperative early return for a waiting render thread.
        // Checking every 64 guest steps keeps the worst-case session-lock
        // hold to ~64 instructions while costing one relaxed atomic load per
        // 64 steps. Without a flag set this branch does nothing.
        if (impl_->stepYieldFlag != nullptr && (executed & 63U) == 0U &&
            impl_->stepYieldFlag->load(std::memory_order_relaxed)) {
            break;
        }
        if (impl_->steps >= impl_->nextVblankStep) {
            impl_->nextVblankStep += kVblankStepPeriod;
            impl_->nv2a.triggerVblank();
            impl_->apu.onVblank();  // phase 21: synthetic APU frame clock (XGSCNT)
            // Phase 22: AC'97 PCM Out bus-master DMA -> AudioBuffer (800 48 kHz
            // frames per 60 Hz virtual blank; headroom-clamped by pumpPcmOut).
            (void)impl_->apu.pumpPcmOut(*impl_->memory, impl_->audio,
                                        McpxApu::kPcmOutFramesPerVblank);
        }
        if (impl_->hle->hasPendingInterrupt() && impl_->hle->deliverPendingInterrupt()) {
            ++impl_->steps;
            ++executed;
            continue;
        }
        if (impl_->cpu.eip == kHostExitAddress) {
            if (impl_->hle->handleThreadReturnAtSentinel()) {
                continue;
            }
            reason = ExitReason::ReturnedFromEntry;
            break;
        }
        std::uint32_t ordinal = 0;
        if (KernelHle::isTrampolineAddress(impl_->cpu.eip, ordinal)) {
            const KernelHle::DispatchResult dispatch = impl_->hle->dispatch(ordinal);
            ++impl_->steps;
            ++executed;
            if (dispatch.exit != ExitReason::None) {
                reason = dispatch.exit;
                error = dispatch.error;
                break;
            }
            if (dispatch.idle) {
                impl_->nv2a.triggerVblank();
                if (impl_->hle->hasPendingInterrupt() && impl_->hle->deliverPendingInterrupt()) {
                    continue;
                }
                reason = ExitReason::Halted;
                error = "all guest threads blocked";
                break;
            }
            continue;
        }
        std::string stepError;
        const ExitReason stepResult = impl_->interpreter->step(stepError);
        ++impl_->steps;
        ++executed;
        if (stepResult != ExitReason::None) {
            reason = stepResult;
            error = stepError;
            break;
        }
    }
    impl_->result.steps = impl_->steps;
    impl_->result.eip = impl_->cpu.eip;
    impl_->result.eax = impl_->cpu.eax;
    // Phase 20: an explicit CairnFramePresent during this batch is a frame
    // boundary (non-flipping demos that present a guest framebuffer).
    if (impl_->hle) {
        const std::uint32_t presents = impl_->hle->framePresentCount();
        if (presents != impl_->lastFramePresents) {
            impl_->lastFramePresents = presents;
            impl_->pgraph.notifyFrameBoundary();
        }
    }
    impl_->busyNs += static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - stepStart)
            .count());
    impl_->progress.steps.store(impl_->steps);
    impl_->progress.eip.store(impl_->cpu.eip);
    impl_->progress.eax.store(impl_->cpu.eax);
    if (reason != ExitReason::None) {
        impl_->finalize(reason, error);
    } else {
        impl_->result.kernelCalls = static_cast<std::uint32_t>(impl_->hle->kernelCalls());
    }
    return impl_->running.load();
}

void RuntimeSession::stop() {
    impl_->stopRequested.store(true);
    std::unique_lock<std::mutex> lock(impl_->stepMutex, std::try_to_lock);
    if (lock.owns_lock() && impl_->running.load() && impl_->loaded) {
        impl_->finalize(ExitReason::Stopped, std::string());
    }
}

bool RuntimeSession::isRunning() const {
    return impl_->running.load();
}

const RunProgress& RuntimeSession::progress() const {
    return impl_->progress;
}

const RunResult& RuntimeSession::result() const {
    return impl_->result;
}

const std::vector<std::string>& RuntimeSession::logs() const {
    static const std::vector<std::string> kEmptyLogs;
    return impl_->hle ? impl_->hle->logs() : kEmptyLogs;
}

std::vector<std::string> RuntimeSession::drainNewLogs() {
    std::vector<std::string> out;
    if (!impl_->hle) {
        return out;
    }
    // Phase 15: the HLE log is a ring that evicts the oldest line once full.
    // Lines are tracked by their monotonic sequence number, so draining stays
    // exact across evictions (lines evicted before being drained are skipped).
    const std::vector<std::string>& all = impl_->hle->logs();
    const std::uint64_t firstSequence = impl_->hle->firstLogSequence();
    const std::uint64_t nextSequence = impl_->hle->nextLogSequence();
    if (impl_->drainedLogs < firstSequence) {
        impl_->drainedLogs = firstSequence;  // older lines were evicted unseen
    }
    if (impl_->drainedLogs < nextSequence) {
        const std::size_t offset =
            static_cast<std::size_t>(impl_->drainedLogs - firstSequence);
        out.assign(all.begin() + static_cast<std::ptrdiff_t>(offset), all.end());
        impl_->drainedLogs = nextSequence;
    }
    return out;
}

// --- Phase 10: save states and raw session state accessors ---------------

bool RuntimeSession::isLoaded() const noexcept {
    return impl_->loaded;
}

CpuState& RuntimeSession::cpu() noexcept {
    return impl_->cpu;
}

const CpuState& RuntimeSession::cpu() const noexcept {
    return impl_->cpu;
}

GuestMemory& RuntimeSession::memory() noexcept {
    return *impl_->memory;
}

const GuestMemory& RuntimeSession::memory() const noexcept {
    return *impl_->memory;
}

KernelHle& RuntimeSession::kernel() noexcept {
    return *impl_->hle;
}

const KernelHle& RuntimeSession::kernel() const noexcept {
    return *impl_->hle;
}

std::uint64_t RuntimeSession::executedSteps() const noexcept {
    return impl_->steps;
}

void RuntimeSession::setExecutedSteps(std::uint64_t steps) noexcept {
    impl_->steps = steps;
}

bool RuntimeSession::saveState(std::vector<std::uint8_t>& outBytes, std::string* error) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (!impl_->loaded || !impl_->hle || !impl_->interpreter) {
        if (error != nullptr) {
            *error = "no loaded session to save";
        }
        return false;
    }
    return cairn::saveState(*this, outBytes, error);
}

bool RuntimeSession::loadState(std::span<const std::uint8_t> bytes, std::string* error) {
    std::lock_guard<std::mutex> lock(impl_->stepMutex);
    if (!impl_->loaded || !impl_->hle || !impl_->interpreter) {
        if (error != nullptr) {
            *error = "no loaded session to load into";
        }
        return false;
    }
    // cairn::loadState validates everything first, restores the state and
    // calls notifyStateLoaded() to re-arm the session for stepping.
    return cairn::loadState(*this, bytes, error);
}

void RuntimeSession::notifyStateLoaded(std::uint64_t restoredSteps) noexcept {
    impl_->steps = restoredSteps;
    impl_->lastFramePresents = impl_->hle ? impl_->hle->framePresentCount() : 0U;
    impl_->stopRequested.store(false);
    impl_->running.store(true);
    impl_->result.steps = impl_->steps;
    impl_->result.eip = impl_->cpu.eip;
    impl_->result.eax = impl_->cpu.eax;
    impl_->result.finalEsp = impl_->cpu.esp;
    impl_->result.exitReason = exitReasonToString(ExitReason::None);
    impl_->result.halted = false;
    impl_->result.error.clear();
    impl_->result.kernelCalls =
        impl_->hle ? static_cast<std::uint32_t>(impl_->hle->kernelCalls()) : 0U;
    impl_->progress.steps.store(impl_->steps);
    impl_->progress.eip.store(impl_->cpu.eip);
    impl_->progress.eax.store(impl_->cpu.eax);
    impl_->progress.running.store(true);
}

}  // namespace cairn
