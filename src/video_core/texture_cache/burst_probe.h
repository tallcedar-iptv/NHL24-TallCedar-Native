// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// nhlport (smooth pack, job 2): why a frame uploads 250 MB of textures. For every texture upload
// the texture cache records why it happened and a cheap content fingerprint. At the end of a GPU
// frame that uploaded at least kBurstBytes, one summary line says how much of it had the same
// content as an upload of the last kSeenSeconds, and how much came back after the garbage
// collector or an unmap threw it away. Diagnostic only: it changes no upload.
// Off with NHLPORT_TC_BURST_LOG=0; otherwise on whenever the diagnostic log is on.

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace VideoCore::Burst {

enum class Why : uint8_t {
    New,           ///< first upload of an image, nothing freed at that address recently
    NewAfterGc,    ///< first upload, an image at the same address was collected by the GC
    NewAfterUnmap, ///< first upload, an image at the same address went with an unmap
    NewAfterOther, ///< first upload, an image at the same address was freed for another reason
    CpuWrite,      ///< the processor wrote the image (page fault)
    CpuMaybe,      ///< small image whose page was touched; content check failed
    GpuWrite,      ///< the card wrote the memory (buffer write over the image)
    CpWrite,       ///< inline command processor write
    Other,
    Count,
};

const char* Name(Why why);

/// Free reasons as the texture cache counts them (VideoCore::Perf::FreeReason).
enum class Freed : uint8_t { Gc, Unmap, Other };

struct Record {
    uint64_t addr = 0;
    uint64_t size = 0;
    uint64_t fp = 0; ///< content fingerprint
    uint32_t width = 0, height = 0;
    uint32_t format = 0;
    Why why = Why::Other;
    double freed_ago_s = -1; ///< for the New* kinds: seconds since that free
};

struct Summary {
    uint64_t frame = 0;
    uint32_t images = 0;
    uint64_t bytes = 0;
    uint64_t bytes_by_why[static_cast<int>(Why::Count)]{};
    uint64_t same_bytes = 0;  ///< content uploaded before within kSeenSeconds
    uint32_t same_images = 0;
    std::vector<Record> records; ///< filled for the first kDetailedBursts bursts
};

class Probe {
public:
    static constexpr uint64_t kBurstBytes = 64ull << 20;
    static constexpr double kSeenSeconds = 300.0;
    static constexpr double kFreedSeconds = 300.0;
    static constexpr size_t kDetailedBursts = 30;
    static constexpr size_t kMaxSeen = 1u << 16;

    /// An image is freed (texture cache FreeImage): remember address, size and last content.
    void NoteFree(uint64_t addr, uint64_t size, uint64_t fp, Freed how, double now_s);
    /// Kind of a first upload at this address.
    Why ClassifyNew(uint64_t addr, uint64_t size, double now_s, double* ago_s) const;
    /// One upload of the current GPU frame. frame = GPU frame number.
    void Add(uint64_t frame, const Record& rec, double now_s);
    /// Closes the frame if a newer one started; true with a summary when it was a burst.
    bool EndFrameIfNew(uint64_t frame, Summary& out);

private:
    struct FreedAt {
        uint64_t size;
        uint64_t fp;
        Freed how;
        double t;
    };
    std::unordered_map<uint64_t, FreedAt> freed_;   ///< by address
    std::unordered_map<uint64_t, double> seen_;     ///< fingerprint -> last upload time
    uint64_t frame_ = ~0ull;
    Summary cur_{};
    size_t bursts_ = 0;
    void Trim(double now_s);
};

std::string FormatSummary(const Summary& s);
std::string FormatRecord(const Record& r);

} // namespace VideoCore::Burst
