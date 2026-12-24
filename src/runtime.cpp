#include "cairn/runtime.hpp"

#include <cstddef>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

#include "cairn/xbe.hpp"

namespace cairn {

namespace {

constexpr std::size_t kMaxLogLines = 256;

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
        GuestMemory memory(kGuestRamSize);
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

        CpuState cpu;
        cpu.eip = image.entryPoint;
        cpu.esp = image.initialEsp;
        cpu.eflags = 0x00000202U;  // reserved bit + IF; DF/CF/PF/ZF/SF/OF clear

        KernelHle hle(memory, cpu, image.heapBase, image.heapLimit, kMaxLogLines);
        CpuLimits limits;
        limits.stackLow = image.stackBottom;
        limits.stackHigh = image.stackTop;
        limits.hasStackBounds = true;
        X86Interpreter interpreter(memory, cpu, limits);

        ExitReason reason = ExitReason::None;
        std::string error;
        std::uint64_t steps = 0;
        while (true) {
            if (progress != nullptr && (steps & 511ULL) == 0ULL) {
                progress->steps.store(steps);
                progress->eip.store(cpu.eip);
                progress->eax.store(cpu.eax);
            }
            if (cpu.eip == kHostExitAddress) {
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

}  // namespace cairn
