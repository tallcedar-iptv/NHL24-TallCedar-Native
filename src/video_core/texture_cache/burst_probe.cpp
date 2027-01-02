// SPDX-FileCopyrightText: Copyright 2026 nhlport
// SPDX-License-Identifier: GPL-2.0-or-later

#include <fmt/format.h>
#include "video_core/texture_cache/burst_probe.h"

namespace VideoCore::Burst {

const char* Name(Why why) {
    switch (why) {
    case Why::New:
        return "new";
    case Why::NewAfterGc:
        return "new-after-gc";
    case Why::NewAfterUnmap:
        return "new-after-unmap";
    case Why::NewAfterOther:
        return "new-after-other-free";
    case Why::CpuWrite:
        return "cpu-write";
    case Why::CpuMaybe:
        return "cpu-maybe";
    case Why::GpuWrite:
        return "gpu-write";
    case Why::CpWrite:
        return "cp-write";
    default:
        return "other";
    }
}

void Probe::Trim(double now_s) {
    if (freed_.size() > kMaxSeen) {
        for (auto it = freed_.begin(); it != freed_.end();) {
            it = now_s - it->second.t > kFreedSeconds ? freed_.erase(it) : std::next(it);
        }
        if (freed_.size() > kMaxSeen) {
            freed_.clear();
        }
    }
    if (seen_.size() > kMaxSeen) {
        for (auto it = seen_.begin(); it != seen_.end();) {
            it = now_s - it->second > kSeenSeconds ? seen_.erase(it) : std::next(it);
        }
        if (seen_.size() > kMaxSeen) {
            seen_.clear();
        }
    }
}

void Probe::NoteFree(uint64_t addr, uint64_t size, uint64_t fp, Freed how, double now_s) {
    freed_[addr] = FreedAt{size, fp, how, now_s};
    Trim(now_s);
}

Why Probe::ClassifyNew(uint64_t addr, uint64_t size, double now_s, double* ago_s) const {
    const auto it = freed_.find(addr);
    if (it == freed_.end() || now_s - it->second.t > kFreedSeconds) {
        return Why::New;
    }
    if (ago_s) {
        *ago_s = now_s - it->second.t;
    }
    (void)size;
    switch (it->second.how) {
    case Freed::Gc:
        return Why::NewAfterGc;
    case Freed::Unmap:
        return Why::NewAfterUnmap;
    default:
        return Why::NewAfterOther;
    }
}

void Probe::Add(uint64_t frame, const Record& rec, double now_s) {
    if (frame != frame_) {
        Summary ignored;
        EndFrameIfNew(frame, ignored);
    }
    cur_.frame = frame;
    ++cur_.images;
    cur_.bytes += rec.size;
    cur_.bytes_by_why[static_cast<int>(rec.why)] += rec.size;
    if (rec.fp != 0) {
        const auto it = seen_.find(rec.fp);
        if (it != seen_.end() && now_s - it->second <= kSeenSeconds) {
            cur_.same_bytes += rec.size;
            ++cur_.same_images;
        }
        seen_[rec.fp] = now_s;
    }
    if (bursts_ < kDetailedBursts && cur_.records.size() < 512) {
        cur_.records.push_back(rec);
    }
    Trim(now_s);
}

bool Probe::EndFrameIfNew(uint64_t frame, Summary& out) {
    if (frame == frame_) {
        return false;
    }
    frame_ = frame;
    const bool burst = cur_.bytes >= kBurstBytes;
    if (burst) {
        out = std::move(cur_);
        if (bursts_ >= kDetailedBursts) {
            out.records.clear();
        }
        ++bursts_;
    }
    cur_ = Summary{};
    return burst;
}

std::string FormatSummary(const Summary& s) {
    std::string why;
    for (int i = 0; i < static_cast<int>(Why::Count); ++i) {
        if (s.bytes_by_why[i]) {
            why += fmt::format(" {} {:.0f}", Name(static_cast<Why>(i)),
                               double(s.bytes_by_why[i]) / (1 << 20));
        }
    }
    return fmt::format("gpu frame {}: {} images {:.0f} MB; MB by reason:{}; same content uploaded "
                       "in the last {:.0f} s: {:.0f} MB in {} images",
                       s.frame, s.images, double(s.bytes) / (1 << 20), why, Probe::kSeenSeconds,
                       double(s.same_bytes) / (1 << 20), s.same_images);
}

std::string FormatRecord(const Record& r) {
    std::string ago = r.freed_ago_s >= 0 ? fmt::format(" freed {:.1f} s ago", r.freed_ago_s) : "";
    return fmt::format("  {:#x} {} KB {}x{} fmt {} {}{} fp {:016x}", r.addr, r.size >> 10, r.width,
                       r.height, r.format, Name(r.why), ago, r.fp);
}

} // namespace VideoCore::Burst
