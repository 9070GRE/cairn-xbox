#include "cairn/savestate.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "cairn/block_cache.hpp"
#include "cairn/guest_memory.hpp"
#include "cairn/kernel_hle.hpp"
#include "cairn/nv2a.hpp"
#include "cairn/runtime.hpp"
#include "cairn/vfs.hpp"

namespace cairn {

namespace {

constexpr std::uint32_t kUnsupportedFlagsMask = ~kSaveStateFlagSparseRle;
constexpr std::size_t kMaxTitleIdTextBytes = 64U;
constexpr std::size_t kMaxVfsPathBytes = 1024U;
constexpr std::size_t kMaxVfsFiles = 65536U;
constexpr std::size_t kMaxVfsDirs = 65536U;
constexpr std::size_t kMaxHeapBlocks = 65536U;
constexpr std::size_t kMaxHeapEvents = 65536U;
constexpr std::size_t kMaxMiscRegisters = 128U;
constexpr std::size_t kMaxRlePageBytes = 8192U;  // PackBits worst case is ~4129

const std::array<std::uint32_t, 256>& crcTable() {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t i = 0; i < 256U; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1U) != 0U ? (0xEDB88320U ^ (c >> 1U)) : (c >> 1U);
            }
            values[i] = c;
        }
        return values;
    }();
    return table;
}

std::uint32_t crc32Update(std::uint32_t crc, const std::uint8_t* data, std::size_t size) noexcept {
    const auto& table = crcTable();
    for (std::size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8U);
    }
    return crc;
}

class StateWriter {
public:
    std::vector<std::uint8_t> bytes;

    void u8(std::uint8_t value) { bytes.push_back(value); }

    void u32(std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU));
        }
    }

    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            bytes.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFU));
        }
    }

    void raw(const void* data, std::size_t size) {
        if (size == 0) {
            return;
        }
        const auto* source = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), source, source + size);
    }

    void text(const std::string& value) {
        u32(static_cast<std::uint32_t>(value.size()));
        raw(value.data(), value.size());
    }
};

class StateReader {
public:
    explicit StateReader(std::span<const std::uint8_t> data) : data_(data) {}

    [[nodiscard]] std::size_t position() const noexcept { return offset_; }
    [[nodiscard]] std::size_t remaining() const noexcept { return data_.size() - offset_; }

    bool u8(std::uint8_t& out) {
        if (remaining() < 1U) {
            return false;
        }
        out = data_[offset_++];
        return true;
    }

    bool u32(std::uint32_t& out) {
        if (remaining() < 4U) {
            return false;
        }
        std::uint32_t value = 0;
        for (int i = 0; i < 4; ++i) {
            value |= static_cast<std::uint32_t>(data_[offset_ + static_cast<std::size_t>(i)]) << (8 * i);
        }
        offset_ += 4U;
        out = value;
        return true;
    }

    bool u64(std::uint64_t& out) {
        if (remaining() < 8U) {
            return false;
        }
        std::uint64_t value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(data_[offset_ + static_cast<std::size_t>(i)]) << (8 * i);
        }
        offset_ += 8U;
        out = value;
        return true;
    }

    bool raw(void* out, std::size_t size) {
        if (remaining() < size) {
            return false;
        }
        if (size > 0) {
            std::memcpy(out, data_.data() + offset_, size);
            offset_ += size;
        }
        return true;
    }

    bool skip(std::size_t size) {
        if (remaining() < size) {
            return false;
        }
        offset_ += size;
        return true;
    }

    bool text(std::string& out, std::size_t maxLength) {
        out.clear();
        std::uint32_t length = 0;
        if (!u32(length) || length > maxLength || remaining() < length) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(data_.data() + offset_), length);
        offset_ += length;
        return true;
    }

    [[nodiscard]] std::span<const std::uint8_t> slice(std::size_t size) const {
        return data_.subspan(offset_, size);
    }

private:
    std::span<const std::uint8_t> data_;
    std::size_t offset_ = 0;
};

// PackBits-style RLE used for sparse zero-heavy guest RAM pages:
//   control 0..127   -> copy the next (control + 1) literal bytes
//   control 129..255 -> repeat the next byte (257 - control) times
//   control 128      -> no-op
void packBitsEncode(const std::uint8_t* input, std::size_t size, std::vector<std::uint8_t>& out) {
    std::size_t i = 0;
    while (i < size) {
        std::size_t run = 1;
        while (i + run < size && run < 128U && input[i + run] == input[i]) {
            ++run;
        }
        if (run >= 3U) {
            out.push_back(static_cast<std::uint8_t>(257U - run));
            out.push_back(input[i]);
            i += run;
            continue;
        }
        const std::size_t start = i;
        std::size_t count = 0;
        while (i < size && count < 128U) {
            if (i + 2U < size && input[i] == input[i + 1U] && input[i] == input[i + 2U]) {
                break;
            }
            ++i;
            ++count;
        }
        if (count == 0U) {
            // Defensive: always make progress (should not happen with run < 3).
            count = 1;
            ++i;
        }
        out.push_back(static_cast<std::uint8_t>(count - 1U));
        out.insert(out.end(), input + start, input + start + count);
    }
}

bool packBitsDecode(const std::uint8_t* input, std::size_t size, std::uint8_t* out, std::size_t outSize) {
    std::size_t i = 0;
    std::size_t o = 0;
    while (i < size) {
        const std::uint8_t control = input[i++];
        if (control < 128U) {
            const std::size_t count = static_cast<std::size_t>(control) + 1U;
            if (i + count > size || o + count > outSize) {
                return false;
            }
            std::memcpy(out + o, input + i, count);
            i += count;
            o += count;
        } else if (control > 128U) {
            const std::size_t count = 257U - static_cast<std::size_t>(control);
            if (i >= size || o + count > outSize) {
                return false;
            }
            std::memset(out + o, input[i], count);
            ++i;
            o += count;
        }
    }
    return o == outSize;
}

struct PageRecord {
    std::uint32_t pageIndex = 0;
    std::uint32_t encoding = 0;  // 0 = raw, 1 = PackBits RLE
    std::size_t dataOffset = 0;  // into the payload span
    std::uint32_t dataLength = 0;
};

bool fail(std::string* error, const std::string& message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

}  // namespace

std::uint32_t saveStateCrc32(std::span<const std::uint8_t> data) noexcept {
    std::uint32_t crc = 0xFFFFFFFFU;
    crc = crc32Update(crc, data.data(), data.size());
    return crc ^ 0xFFFFFFFFU;
}

bool saveState(RuntimeSession& session,
               std::vector<std::uint8_t>& outBytes,
               std::string* error) {
    outBytes.clear();
    if (!session.isLoaded()) {
        return fail(error, "no loaded session to save");
    }
    try {
        const GuestMemory& memory = session.memory();
        const std::uint32_t ramSize = static_cast<std::uint32_t>(memory.size());
        if (ramSize == 0U || (ramSize % kSaveStatePageSize) != 0U) {
            return fail(error, "guest RAM size is not a multiple of the 4 KiB page size");
        }
        const std::uint32_t pageCount = ramSize / kSaveStatePageSize;

        StateWriter payload;
        payload.text(session.result().titleId);
        payload.u64(session.executedSteps());

        // CPU registers (EAX ECX EDX EBX ESP EBP ESI EDI EIP EFLAGS).
        const CpuState& cpu = session.cpu();
        payload.u32(cpu.eax);
        payload.u32(cpu.ecx);
        payload.u32(cpu.edx);
        payload.u32(cpu.ebx);
        payload.u32(cpu.esp);
        payload.u32(cpu.ebp);
        payload.u32(cpu.esi);
        payload.u32(cpu.edi);
        payload.u32(cpu.eip);
        payload.u32(cpu.eflags);
        // Phase 11 (CRNS v2): x87 FPU state — 8 double registers + CW/SW/TAG/TOP.
        for (int i = 0; i < X87State::kStackSize; ++i) {
            payload.u64(std::bit_cast<std::uint64_t>(cpu.x87.regs[i]));
        }
        payload.u32(cpu.x87.controlWord);
        payload.u32(cpu.x87.statusWord);
        payload.u32(cpu.x87.tagWord);
        payload.u32(cpu.x87.top);
        // Phase 12 (CRNS v3): segment selectors, FS.base (TEB), synthetic TSC,
        // XMM0..XMM7 and MXCSR.
        payload.u32(cpu.cs);
        payload.u32(cpu.ds);
        payload.u32(cpu.es);
        payload.u32(cpu.fs);
        payload.u32(cpu.gs);
        payload.u32(cpu.ss);
        payload.u32(cpu.fsBase);
        payload.u64(cpu.tsc);
        for (int i = 0; i < XmmState::kRegCount; ++i) {
            payload.raw(cpu.xmm.regs[i], XmmState::kRegBytes);
        }
        payload.u32(cpu.xmm.mxcsr);

        // NV2A 2D register model.
        const Nv2a2DState nv2a = session.nv2a().saveState();
        payload.u32(nv2a.pcrtcIntr);
        payload.u32(nv2a.pcrtcIntrEn);
        payload.u32(nv2a.pcrtcStart);
        payload.u32(nv2a.pfbCfg0);
        payload.u32(nv2a.width);
        payload.u32(nv2a.height);
        payload.u32(nv2a.enabled ? 1U : 0U);
        payload.u32(nv2a.dirty ? 1U : 0U);
        payload.u32(nv2a.pfifoDmaPut);
        payload.u32(nv2a.pfifoDmaGet);
        payload.u32(nv2a.pushBufferAddress);
        payload.u32(nv2a.pushBufferLength);
        for (const std::uint32_t reg : nv2a.pramdac) {
            payload.u32(reg);
        }
        payload.u32(static_cast<std::uint32_t>(nv2a.misc.size()));
        for (const auto& entry : nv2a.misc) {
            payload.u32(entry.first);
            payload.u32(entry.second);
        }

        // KernelHle heap / event / counter / APU snapshot.
        const KernelHle::HeapState heap = session.kernel().saveHeapState();
        payload.u32(heap.heapBump);
        payload.u32(static_cast<std::uint32_t>(heap.freeBlocks.size()));
        for (const auto& block : heap.freeBlocks) {
            payload.u32(block.first);
            payload.u32(block.second);
        }
        payload.u32(static_cast<std::uint32_t>(heap.allocated.size()));
        for (const auto& block : heap.allocated) {
            payload.u32(block.first);
            payload.u32(block.second);
        }
        payload.u32(static_cast<std::uint32_t>(heap.events.size()));
        for (const auto& entry : heap.events) {
            payload.u32(entry.first);
            payload.u32(entry.second ? 1U : 0U);
        }
        payload.u64(heap.tickCount);
        payload.u64(heap.systemTime);
        payload.u64(heap.kernelCalls);
        payload.u32(heap.framePresentCount);
        payload.u32(heap.patternCount);
        payload.u32(heap.audioSubmitCount);
        payload.u32(heap.audioToneCount);
        payload.u32(heap.apuControl);
        payload.u32(heap.apuPcmOutVolume);
        payload.u32(heap.apuSampleRate);
        payload.u32(heap.currentIrql);

        // VirtualFileSystem T:/U: memory files, dirs and open handles.
        const VirtualFileSystem::Snapshot vfsSnapshot = session.vfs().saveMemoryState();
        payload.u32(static_cast<std::uint32_t>(vfsSnapshot.files.size()));
        for (const auto& file : vfsSnapshot.files) {
            payload.u8(static_cast<std::uint8_t>(file.drive));
            payload.text(file.path);
            payload.text(file.displayPath);
            payload.u32(static_cast<std::uint32_t>(file.data.size()));
            payload.raw(file.data.data(), file.data.size());
        }
        payload.u32(static_cast<std::uint32_t>(vfsSnapshot.dirs.size()));
        for (const auto& dir : vfsSnapshot.dirs) {
            payload.u8(static_cast<std::uint8_t>(dir.drive));
            payload.text(dir.path);
        }
        payload.u32(static_cast<std::uint32_t>(vfsSnapshot.handles.size()));
        for (const auto& handle : vfsSnapshot.handles) {
            payload.u32(handle.handle);
            payload.u8(static_cast<std::uint8_t>(handle.drive));
            payload.text(handle.path);
            payload.u32(handle.writable ? 1U : 0U);
            payload.u64(handle.position);
            payload.u64(handle.discOffset);
            payload.u64(handle.discSize);
        }

        // Sparse guest RAM: store only 4 KiB pages containing a non-zero byte.
        StateWriter pageRecords;
        std::vector<std::uint8_t> page(kSaveStatePageSize, 0);
        std::vector<std::uint8_t> rle;
        std::uint32_t storedPages = 0;
        for (std::uint32_t pageIndex = 0; pageIndex < pageCount; ++pageIndex) {
            const std::uint32_t address = pageIndex * kSaveStatePageSize;
            if (!memory.read(address,
                             std::span<std::byte>(reinterpret_cast<std::byte*>(page.data()),
                                                  page.size()))) {
                return fail(error, "failed to read guest RAM page " + std::to_string(pageIndex));
            }
            bool nonZero = false;
            for (const std::uint8_t value : page) {
                if (value != 0U) {
                    nonZero = true;
                    break;
                }
            }
            if (!nonZero) {
                continue;
            }
            rle.clear();
            packBitsEncode(page.data(), page.size(), rle);
            const bool useRle = rle.size() < page.size();
            const std::uint8_t* data = useRle ? rle.data() : page.data();
            const std::size_t length = useRle ? rle.size() : page.size();
            pageRecords.u32(pageIndex);
            pageRecords.u32(useRle ? 1U : 0U);
            pageRecords.u32(static_cast<std::uint32_t>(length));
            pageRecords.raw(data, length);
            ++storedPages;
        }
        payload.u32(kSaveStatePageSize);
        payload.u32(pageCount);
        payload.u32(storedPages);
        payload.bytes.insert(payload.bytes.end(), pageRecords.bytes.begin(), pageRecords.bytes.end());

        const std::size_t totalSize = static_cast<std::size_t>(kSaveStateHeaderSize) + payload.bytes.size();
        if (totalSize > kSaveStateMaxBytes) {
            return fail(error, "save state exceeds the 128 MiB safety cap");
        }
        const std::uint32_t crc = saveStateCrc32(
            std::span<const std::uint8_t>(payload.bytes.data(), payload.bytes.size()));

        StateWriter header;
        header.raw(kSaveStateMagic, sizeof(kSaveStateMagic));
        header.u32(kSaveStateVersion);
        header.u32(kSaveStateFlagSparseRle);
        header.u32(static_cast<std::uint32_t>(payload.bytes.size()));
        header.u32(crc);
        header.u32(static_cast<std::uint32_t>(totalSize));
        header.u32(0U);
        header.u32(0U);

        outBytes.reserve(totalSize);
        outBytes.insert(outBytes.end(), header.bytes.begin(), header.bytes.end());
        outBytes.insert(outBytes.end(), payload.bytes.begin(), payload.bytes.end());
        return true;
    } catch (const std::exception& ex) {
        outBytes.clear();
        return fail(error, std::string("save state failed: ") + ex.what());
    } catch (...) {
        outBytes.clear();
        return fail(error, "save state failed: unknown exception");
    }
}

bool loadState(RuntimeSession& session,
               std::span<const std::uint8_t> bytes,
               std::string* error) {
    if (!session.isLoaded()) {
        return fail(error, "no loaded session to load into");
    }
    try {
        if (bytes.size() < kSaveStateHeaderSize) {
            return fail(error, "save state is too small (" + std::to_string(bytes.size()) + " bytes)");
        }
        if (std::memcmp(bytes.data(), kSaveStateMagic, sizeof(kSaveStateMagic)) != 0) {
            return fail(error, "bad save state magic (expected CRNS)");
        }
        StateReader header(bytes.subspan(0, kSaveStateHeaderSize));
        std::uint8_t magic[4] = {};
        (void)header.raw(magic, sizeof(magic));
        std::uint32_t version = 0;
        std::uint32_t flags = 0;
        std::uint32_t payloadSize = 0;
        std::uint32_t storedCrc = 0;
        std::uint32_t totalSize = 0;
        std::uint32_t reserved0 = 0;
        std::uint32_t reserved1 = 0;
        if (!header.u32(version) || !header.u32(flags) || !header.u32(payloadSize) ||
            !header.u32(storedCrc) || !header.u32(totalSize) || !header.u32(reserved0) ||
            !header.u32(reserved1)) {
            return fail(error, "save state header is truncated");
        }
        if (version != kSaveStateVersion) {
            return fail(error, "unsupported save state version " + std::to_string(version));
        }
        if ((flags & kUnsupportedFlagsMask) != 0U) {
            return fail(error, "save state uses unsupported flags");
        }
        if (totalSize != bytes.size() || payloadSize != bytes.size() - kSaveStateHeaderSize) {
            return fail(error, "save state size fields do not match the blob length");
        }
        const auto payload = bytes.subspan(kSaveStateHeaderSize);
        const std::uint32_t actualCrc = saveStateCrc32(payload);
        if (actualCrc != storedCrc) {
            return fail(error, "save state CRC-32 mismatch (corrupt data)");
        }

        // --- Parse and validate everything before touching the session ---
        StateReader reader(payload);
        std::string titleId;
        if (!reader.text(titleId, kMaxTitleIdTextBytes)) {
            return fail(error, "corrupt save state: Title ID field");
        }
        if (titleId != session.result().titleId) {
            return fail(error, "save state is for a different Title ID (\"" + titleId +
                                   "\" != current \"" + session.result().titleId + "\")");
        }
        std::uint64_t steps = 0;
        if (!reader.u64(steps)) {
            return fail(error, "corrupt save state: step count");
        }
        CpuState cpu;
        if (!reader.u32(cpu.eax) || !reader.u32(cpu.ecx) || !reader.u32(cpu.edx) ||
            !reader.u32(cpu.ebx) || !reader.u32(cpu.esp) || !reader.u32(cpu.ebp) ||
            !reader.u32(cpu.esi) || !reader.u32(cpu.edi) || !reader.u32(cpu.eip) ||
            !reader.u32(cpu.eflags)) {
            return fail(error, "corrupt save state: CPU registers");
        }
        for (int i = 0; i < X87State::kStackSize; ++i) {
            std::uint64_t bits = 0;
            if (!reader.u64(bits)) {
                return fail(error, "corrupt save state: x87 registers");
            }
            cpu.x87.regs[i] = std::bit_cast<double>(bits);
        }
        {
            std::uint32_t cw = 0;
            std::uint32_t sw = 0;
            std::uint32_t tw = 0;
            std::uint32_t top = 0;
            if (!reader.u32(cw) || !reader.u32(sw) || !reader.u32(tw) || !reader.u32(top)) {
                return fail(error, "corrupt save state: x87 control/status words");
            }
            if (cw > 0xFFFFU || sw > 0xFFFFU || tw > 0xFFFFU || top > 7U) {
                return fail(error, "corrupt save state: invalid x87 state");
            }
            cpu.x87.controlWord = static_cast<std::uint16_t>(cw);
            cpu.x87.statusWord = static_cast<std::uint16_t>(sw);
            cpu.x87.tagWord = static_cast<std::uint16_t>(tw);
            cpu.x87.top = static_cast<std::uint8_t>(top);
        }
        {
            std::uint32_t cs = 0;
            std::uint32_t ds = 0;
            std::uint32_t es = 0;
            std::uint32_t fs = 0;
            std::uint32_t gs = 0;
            std::uint32_t ss = 0;
            std::uint32_t fsBase = 0;
            std::uint64_t tsc = 0;
            std::uint32_t mxcsr = 0;
            if (!reader.u32(cs) || !reader.u32(ds) || !reader.u32(es) || !reader.u32(fs) ||
                !reader.u32(gs) || !reader.u32(ss)) {
                return fail(error, "corrupt save state: segment selectors");
            }
            if (cs > 0xFFFFU || ds > 0xFFFFU || es > 0xFFFFU || fs > 0xFFFFU ||
                gs > 0xFFFFU || ss > 0xFFFFU) {
                return fail(error, "corrupt save state: invalid segment selector");
            }
            if (!reader.u32(fsBase) || !reader.u64(tsc)) {
                return fail(error, "corrupt save state: TEB base / TSC");
            }
            if (fsBase != kTebBase) {
                return fail(error, "save state has an invalid TEB base (FS.base)");
            }
            for (int i = 0; i < XmmState::kRegCount; ++i) {
                if (!reader.raw(cpu.xmm.regs[i], XmmState::kRegBytes)) {
                    return fail(error, "corrupt save state: XMM registers");
                }
            }
            if (!reader.u32(mxcsr)) {
                return fail(error, "corrupt save state: MXCSR");
            }
            if (mxcsr > 0xFFFFU) {
                return fail(error, "corrupt save state: invalid MXCSR");
            }
            cpu.cs = static_cast<std::uint16_t>(cs);
            cpu.ds = static_cast<std::uint16_t>(ds);
            cpu.es = static_cast<std::uint16_t>(es);
            cpu.fs = static_cast<std::uint16_t>(fs);
            cpu.gs = static_cast<std::uint16_t>(gs);
            cpu.ss = static_cast<std::uint16_t>(ss);
            cpu.fsBase = fsBase;
            cpu.tsc = tsc;
            cpu.xmm.mxcsr = mxcsr;
        }

        Nv2a2DState nv2a;
        std::uint32_t enabledFlag = 0;
        std::uint32_t dirtyFlag = 0;
        std::uint32_t miscCount = 0;
        if (!reader.u32(nv2a.pcrtcIntr) || !reader.u32(nv2a.pcrtcIntrEn) ||
            !reader.u32(nv2a.pcrtcStart) || !reader.u32(nv2a.pfbCfg0) ||
            !reader.u32(nv2a.width) || !reader.u32(nv2a.height) ||
            !reader.u32(enabledFlag) || !reader.u32(dirtyFlag) ||
            !reader.u32(nv2a.pfifoDmaPut) || !reader.u32(nv2a.pfifoDmaGet) ||
            !reader.u32(nv2a.pushBufferAddress) || !reader.u32(nv2a.pushBufferLength)) {
            return fail(error, "corrupt save state: NV2A registers");
        }
        nv2a.enabled = enabledFlag != 0U;
        nv2a.dirty = dirtyFlag != 0U;
        for (std::uint32_t i = 0; i < nv2a.pramdac.size(); ++i) {
            if (!reader.u32(nv2a.pramdac[i])) {
                return fail(error, "corrupt save state: PRAMDAC window");
            }
        }
        if (!reader.u32(miscCount) || miscCount > kMaxMiscRegisters) {
            return fail(error, "corrupt save state: NV2A misc register count");
        }
        nv2a.misc.reserve(miscCount);
        for (std::uint32_t i = 0; i < miscCount; ++i) {
            std::uint32_t address = 0;
            std::uint32_t value = 0;
            if (!reader.u32(address) || !reader.u32(value)) {
                return fail(error, "corrupt save state: NV2A misc registers");
            }
            nv2a.misc.emplace_back(address, value);
        }
        if (!Nv2a2D::isValidState(nv2a, session.memory().size())) {
            return fail(error, "save state has invalid NV2A register values");
        }

        KernelHle::HeapState heap;
        std::uint32_t freeCount = 0;
        std::uint32_t allocCount = 0;
        std::uint32_t eventCount = 0;
        if (!reader.u32(heap.heapBump) || !reader.u32(freeCount) || freeCount > kMaxHeapBlocks) {
            return fail(error, "corrupt save state: HLE heap header");
        }
        heap.freeBlocks.reserve(freeCount);
        for (std::uint32_t i = 0; i < freeCount; ++i) {
            std::uint32_t address = 0;
            std::uint32_t size = 0;
            if (!reader.u32(address) || !reader.u32(size)) {
                return fail(error, "corrupt save state: HLE free block table");
            }
            heap.freeBlocks.emplace_back(address, size);
        }
        if (!reader.u32(allocCount) || allocCount > kMaxHeapBlocks) {
            return fail(error, "corrupt save state: HLE allocation count");
        }
        heap.allocated.reserve(allocCount);
        for (std::uint32_t i = 0; i < allocCount; ++i) {
            std::uint32_t address = 0;
            std::uint32_t size = 0;
            if (!reader.u32(address) || !reader.u32(size)) {
                return fail(error, "corrupt save state: HLE allocation table");
            }
            heap.allocated.emplace_back(address, size);
        }
        if (!reader.u32(eventCount) || eventCount > kMaxHeapEvents) {
            return fail(error, "corrupt save state: HLE event count");
        }
        heap.events.reserve(eventCount);
        for (std::uint32_t i = 0; i < eventCount; ++i) {
            std::uint32_t address = 0;
            std::uint32_t signaled = 0;
            if (!reader.u32(address) || !reader.u32(signaled)) {
                return fail(error, "corrupt save state: HLE event table");
            }
            heap.events.emplace_back(address, signaled != 0U);
        }
        if (!reader.u64(heap.tickCount) || !reader.u64(heap.systemTime) ||
            !reader.u64(heap.kernelCalls) || !reader.u32(heap.framePresentCount) ||
            !reader.u32(heap.patternCount) || !reader.u32(heap.audioSubmitCount) ||
            !reader.u32(heap.audioToneCount) || !reader.u32(heap.apuControl) ||
            !reader.u32(heap.apuPcmOutVolume) || !reader.u32(heap.apuSampleRate) ||
            !reader.u32(heap.currentIrql)) {
            return fail(error, "corrupt save state: HLE counters");
        }
        if (!session.kernel().isValidHeapState(heap)) {
            return fail(error, "save state has invalid HLE heap values");
        }

        VirtualFileSystem::Snapshot vfsSnapshot;
        std::uint32_t fileCount = 0;
        if (!reader.u32(fileCount) || fileCount > kMaxVfsFiles) {
            return fail(error, "corrupt save state: VFS file count");
        }
        vfsSnapshot.files.reserve(fileCount);
        for (std::uint32_t i = 0; i < fileCount; ++i) {
            std::uint8_t drive = 0;
            VirtualFileSystem::SnapshotFile file;
            std::uint32_t dataLength = 0;
            if (!reader.u8(drive) || !reader.text(file.path, kMaxVfsPathBytes) ||
                !reader.text(file.displayPath, kMaxVfsPathBytes) || !reader.u32(dataLength) ||
                dataLength > kVfsMaxMemoryFileSize) {
                return fail(error, "corrupt save state: VFS file record");
            }
            file.drive = static_cast<char>(drive);
            if (reader.remaining() < dataLength) {
                return fail(error, "corrupt save state: VFS file data truncated");
            }
            const auto data = reader.slice(dataLength);
            file.data.assign(reinterpret_cast<const std::byte*>(data.data()),
                             reinterpret_cast<const std::byte*>(data.data()) + data.size());
            (void)reader.skip(dataLength);
            vfsSnapshot.files.push_back(std::move(file));
        }
        std::uint32_t dirCount = 0;
        if (!reader.u32(dirCount) || dirCount > kMaxVfsDirs) {
            return fail(error, "corrupt save state: VFS directory count");
        }
        vfsSnapshot.dirs.reserve(dirCount);
        for (std::uint32_t i = 0; i < dirCount; ++i) {
            std::uint8_t drive = 0;
            VirtualFileSystem::SnapshotDir dir;
            if (!reader.u8(drive) || !reader.text(dir.path, kMaxVfsPathBytes)) {
                return fail(error, "corrupt save state: VFS directory record");
            }
            dir.drive = static_cast<char>(drive);
            vfsSnapshot.dirs.push_back(std::move(dir));
        }
        std::uint32_t handleCount = 0;
        if (!reader.u32(handleCount) || handleCount > kVfsMaxOpenHandles) {
            return fail(error, "corrupt save state: VFS handle count");
        }
        vfsSnapshot.handles.reserve(handleCount);
        for (std::uint32_t i = 0; i < handleCount; ++i) {
            VirtualFileSystem::SnapshotHandle handle;
            std::uint8_t drive = 0;
            std::uint32_t writable = 0;
            if (!reader.u32(handle.handle) || !reader.u8(drive) ||
                !reader.text(handle.path, kMaxVfsPathBytes) || !reader.u32(writable) ||
                !reader.u64(handle.position) || !reader.u64(handle.discOffset) ||
                !reader.u64(handle.discSize)) {
                return fail(error, "corrupt save state: VFS handle record");
            }
            handle.drive = static_cast<char>(drive);
            handle.writable = writable != 0U;
            vfsSnapshot.handles.push_back(std::move(handle));
        }
        std::string vfsError;
        if (!session.vfs().isValidMemoryState(vfsSnapshot, &vfsError)) {
            return fail(error, "save state VFS snapshot rejected: " + vfsError);
        }

        const std::size_t ramSize = session.memory().size();
        std::uint32_t pageSize = 0;
        std::uint32_t pageCount = 0;
        std::uint32_t storedCount = 0;
        if (!reader.u32(pageSize) || !reader.u32(pageCount) || !reader.u32(storedCount)) {
            return fail(error, "corrupt save state: RAM page table header");
        }
        if (pageSize != kSaveStatePageSize || ramSize % kSaveStatePageSize != 0U ||
            static_cast<std::size_t>(pageCount) * kSaveStatePageSize != ramSize) {
            return fail(error, "save state guest RAM page layout does not match this session");
        }
        if (storedCount > pageCount) {
            return fail(error, "corrupt save state: stored page count exceeds page count");
        }
        std::vector<PageRecord> pages;
        pages.reserve(storedCount);
        std::vector<std::uint8_t> scratch(kSaveStatePageSize, 0);
        std::uint32_t previousIndex = 0;
        bool havePrevious = false;
        for (std::uint32_t i = 0; i < storedCount; ++i) {
            PageRecord record;
            if (!reader.u32(record.pageIndex) || !reader.u32(record.encoding) ||
                !reader.u32(record.dataLength)) {
                return fail(error, "corrupt save state: page record header");
            }
            if (record.pageIndex >= pageCount || (havePrevious && record.pageIndex <= previousIndex)) {
                return fail(error, "corrupt save state: page index out of range or not ascending");
            }
            havePrevious = true;
            previousIndex = record.pageIndex;
            if (record.encoding == 0U) {
                if (record.dataLength != kSaveStatePageSize) {
                    return fail(error, "corrupt save state: raw page has the wrong size");
                }
            } else if (record.encoding == 1U) {
                if (record.dataLength == 0U || record.dataLength > kMaxRlePageBytes) {
                    return fail(error, "corrupt save state: RLE page size out of range");
                }
            } else {
                return fail(error, "corrupt save state: unknown page encoding");
            }
            if (reader.remaining() < record.dataLength) {
                return fail(error, "corrupt save state: page data truncated");
            }
            record.dataOffset = reader.position();
            const auto pageData = reader.slice(record.dataLength);
            if (record.encoding == 0U) {
                std::memcpy(scratch.data(), pageData.data(), kSaveStatePageSize);
            } else if (!packBitsDecode(pageData.data(), pageData.size(), scratch.data(),
                                       kSaveStatePageSize)) {
                return fail(error, "corrupt save state: RLE page does not decode to 4 KiB");
            }
            (void)reader.skip(record.dataLength);
            pages.push_back(record);
        }
        if (reader.remaining() != 0U) {
            return fail(error, "corrupt save state: " + std::to_string(reader.remaining()) +
                                   " trailing payload bytes");
        }

        // --- Everything validated: apply atomically from here on ---
        // Restoring RAM changes guest code bytes, so drop every cached block
        // (this also bumps the epoch, invalidating any interpreter cursor).
        session.blockCache().invalidateAll();

        GuestMemory& memory = session.memory();
        std::vector<std::uint8_t> zeroPage(kSaveStatePageSize, 0);
        for (std::uint32_t pageIndex = 0; pageIndex < pageCount; ++pageIndex) {
            const std::uint32_t address = pageIndex * kSaveStatePageSize;
            if (!memory.write(address,
                              std::span<const std::byte>(reinterpret_cast<const std::byte*>(zeroPage.data()),
                                                         zeroPage.size()))) {
                return fail(error, "failed to clear guest RAM page " + std::to_string(pageIndex));
            }
        }
        for (const PageRecord& record : pages) {
            const auto pageData = payload.subspan(record.dataOffset, record.dataLength);
            if (record.encoding == 0U) {
                std::memcpy(scratch.data(), pageData.data(), kSaveStatePageSize);
            } else {
                (void)packBitsDecode(pageData.data(), pageData.size(), scratch.data(),
                                     kSaveStatePageSize);
            }
            const std::uint32_t address = record.pageIndex * kSaveStatePageSize;
            if (!memory.write(address,
                              std::span<const std::byte>(reinterpret_cast<const std::byte*>(scratch.data()),
                                                         scratch.size()))) {
                return fail(error, "failed to restore guest RAM page " +
                                       std::to_string(record.pageIndex));
            }
        }

        CpuState& liveCpu = session.cpu();
        liveCpu.eax = cpu.eax;
        liveCpu.ecx = cpu.ecx;
        liveCpu.edx = cpu.edx;
        liveCpu.ebx = cpu.ebx;
        liveCpu.esp = cpu.esp;
        liveCpu.ebp = cpu.ebp;
        liveCpu.esi = cpu.esi;
        liveCpu.edi = cpu.edi;
        liveCpu.eip = cpu.eip;
        liveCpu.eflags = cpu.eflags;
        liveCpu.x87 = cpu.x87;
        liveCpu.xmm = cpu.xmm;
        liveCpu.cs = cpu.cs;
        liveCpu.ds = cpu.ds;
        liveCpu.es = cpu.es;
        liveCpu.fs = cpu.fs;
        liveCpu.gs = cpu.gs;
        liveCpu.ss = cpu.ss;
        liveCpu.fsBase = cpu.fsBase;
        liveCpu.tsc = cpu.tsc;

        if (!session.nv2a().restoreState(nv2a)) {
            return fail(error, "failed to restore NV2A registers");
        }
        if (!session.kernel().restoreHeapState(heap)) {
            return fail(error, "failed to restore HLE heap state");
        }
        if (!session.vfs().restoreMemoryState(vfsSnapshot, &vfsError)) {
            return fail(error, "failed to restore VFS state: " + vfsError);
        }
        session.setExecutedSteps(steps);
        // Re-arm the live session (clears the stop flag / old exit result and
        // updates progress) so the restored state can be stepped immediately.
        session.notifyStateLoaded(steps);
        return true;
    } catch (const std::exception& ex) {
        return fail(error, std::string("load state failed: ") + ex.what());
    } catch (...) {
        return fail(error, "load state failed: unknown exception");
    }
}

}  // namespace cairn
