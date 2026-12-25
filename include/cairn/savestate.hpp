#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace cairn {

class RuntimeSession;

// Phase 10/11/12 save states: a lightweight versioned binary snapshot ("CRNS",
// version 3) of a live RuntimeSession. Version 2 added the phase-11 x87 FPU
// state (8 double registers + CW/SW/TAG/TOP) and the HLE current IRQL;
// version 3 adds the phase-12 SSE register file (XMM0..XMM7 + MXCSR), the x86
// segment selectors, FS.base (guest TEB base, validated against kTebBase) and
// the deterministic RDTSC counter. Older snapshots are rejected cleanly as an
// unsupported version.
//
// Layout (little-endian):
//   0   magic[4]      'C' 'R' 'N' 'S'
//   4   u32 version   3
//   8   u32 flags     bit 0 = sparse 4 KiB pages may use PackBits RLE
//   12  u32 payloadSize
//   16  u32 crc32     CRC-32 (IEEE 802.3) of the payload bytes
//   20  u32 totalSize header + payload (quick sanity check)
//   24  u32 reserved 0
//   28  u32 reserved 0
//   32  payload:
//       Title ID string, step count, CPU registers (EAX..EDI, EIP, EFLAGS),
//       x87 FPU state (8 doubles + control/status/tag words + TOP),
//       segment selectors (CS/DS/ES/FS/GS/SS), FS.base (TEB), TSC, XMM0..7,
//       MXCSR (phase 12, CRNS v3),
//       Nv2a2D registers (PCRTC_START/INTR, PFB_CFG0, resolution, PRAMDAC,
//       misc stubs, PFIFO DMA stubs, staged pushbuffer registers),
//       KernelHle heap/event/counter/APU/IRQL snapshot,
//       VirtualFileSystem T:/U: memory files, directories and open handles,
//       sparse guest RAM pages: only 4 KiB pages that contain a non-zero byte
//       are stored (raw, or PackBits RLE when that is smaller) - a typical
//       demo state is tens to a few hundred KiB instead of 64 MiB.
//
// saveState() never mutates the session. loadState() validates the magic,
// version, flags, size, CRC-32, Title ID, every table bound and every page
// before touching any live state, so a corrupt or foreign snapshot is rejected
// and the running session stays exactly as it was. On success the guest RAM,
// CPU, NV2A, HLE heap and VFS are restored identically, the block cache is
// invalidated (cached code and interpreter cursors are stale after a RAM
// restore) and RuntimeSession::loadState() re-arms the session for stepping.
//
// Not included in a save state: host audio ring buffer contents, pending
// PGRAPH pushbuffers / rasteriser surfaces, and the host save hook (persisted
// T:/U: files on disk are not rewritten by a load).

inline constexpr std::uint32_t kSaveStateVersion = 3U;
inline constexpr std::uint32_t kSaveStateHeaderSize = 32U;
inline constexpr std::uint32_t kSaveStatePageSize = 4096U;
inline constexpr std::uint32_t kSaveStateFlagSparseRle = 0x00000001U;
inline constexpr std::size_t kSaveStateMaxBytes = 128U * 1024U * 1024U;  // 128 MiB safety cap
inline constexpr std::uint8_t kSaveStateMagic[4] = {'C', 'R', 'N', 'S'};

// CRC-32 (IEEE 802.3, reflected polynomial 0xEDB88320).
[[nodiscard]] std::uint32_t saveStateCrc32(std::span<const std::uint8_t> data) noexcept;

// Serializes the complete state of a loaded session into outBytes.
[[nodiscard]] bool saveState(RuntimeSession& session,
                             std::vector<std::uint8_t>& outBytes,
                             std::string* error = nullptr);

// Validates bytes and restores them into the session. Returns false and fills
// *error without modifying the session when the snapshot is invalid.
[[nodiscard]] bool loadState(RuntimeSession& session,
                             std::span<const std::uint8_t> bytes,
                             std::string* error = nullptr);

}  // namespace cairn
