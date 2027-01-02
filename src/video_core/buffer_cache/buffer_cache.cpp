// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <magic_enum/magic_enum.hpp>

#include "common/diag_log.h"
#include "common/alignment.h"
#include "common/thread.h"
#include "core/debug_state.h"
#include "core/memory.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "common/ab_switch.h"
#include "common/parallel_copy.h"
#include "video_core/perf_counters.h"
#include "video_core/buffer_cache/memory_tracker.h"
#include "video_core/buffer_cache/region_definitions.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"
#include "video_core/vram_reclaim.h"

#include <vk_mem_alloc.h>

namespace VideoCore {

static constexpr size_t GDS_BUFFER_SIZE = 64_KB;
static constexpr size_t STREAM_BUFFER_SIZE = 128_MB;

static constexpr auto ARENA_USAGE =
    vk::BufferUsageFlagBits::eTransferSrc | vk::BufferUsageFlagBits::eTransferDst |
    vk::BufferUsageFlagBits::eUniformBuffer | vk::BufferUsageFlagBits::eStorageBuffer |
    vk::BufferUsageFlagBits::eIndexBuffer | vk::BufferUsageFlagBits::eVertexBuffer |
    vk::BufferUsageFlagBits::eIndirectBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress;

std::optional<u32> FindMemoryType(const vk::PhysicalDeviceMemoryProperties& properties,
                                  vk::MemoryPropertyFlags wanted, u32 memory_type_bits) {
    for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
        if (((memory_type_bits >> i) & 1) == 0) {
            continue;
        }
        const auto flags = properties.memoryTypes[i].propertyFlags;
        if ((flags & wanted) == wanted) {
            return i;
        }
    }
    return std::nullopt;
}

BufferCache::BufferCache(const Vulkan::Instance& instance_, Vulkan::Scheduler& scheduler_,
                         Vulkan::Runtime& runtime_, AmdGpu::Liverpool* liverpool_,
                         TextureCache& texture_cache_, PageManager& tracker)
    : instance{instance_}, scheduler{scheduler_}, runtime{runtime_},
      staging_pool{runtime_.GetStagingPool()}, liverpool{liverpool_},
      memory{Core::Memory::Instance()}, texture_cache{texture_cache_},
      memory_tracker{std::make_unique<MemoryTracker>(tracker)},
      stream_buffer{instance, scheduler, MemoryType::Stream, STREAM_BUFFER_SIZE},
      gds_buffer{instance, 0, GDS_BUFFER_SIZE, MemoryType::Stream, "GDS Buffer"},
      transfer_semaphore{instance}, memory_semaphore{instance} {
    // nhlport: readback copies on a second queue (NHLPORT_READBACK_DRAIN=1 restores Finish()).
    {
        const char* env = std::getenv("NHLPORT_READBACK_DRAIN");
        transfer_readbacks = !(env && env[0] == '1');
        if (transfer_readbacks) {
            const vk::CommandPoolCreateInfo pool_ci = {
                .flags = vk::CommandPoolCreateFlagBits::eTransient |
                         vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
                .queueFamilyIndex = instance.GetTransferQueueFamilyIndex(),
            };
            auto [pool_result, pool] = instance.GetDevice().createCommandPoolUnique(pool_ci);
            ASSERT_MSG(pool_result == vk::Result::eSuccess, "Failed to create transfer pool: {}",
                       vk::to_string(pool_result));
            transfer_pool = std::move(pool);
            const vk::CommandBufferAllocateInfo alloc_info = {
                .commandPool = *transfer_pool,
                .level = vk::CommandBufferLevel::ePrimary,
                .commandBufferCount = 1,
            };
            const auto alloc_result =
                instance.GetDevice().allocateCommandBuffers(&alloc_info, &transfer_cmdbuf);
            ASSERT_MSG(alloc_result == vk::Result::eSuccess, "Failed to allocate transfer cmdbuf");
            LOG_INFO(
                Render, "Readbacks use {} (per-range submission waits)",
                instance.GetTransferQueueFamilyIndex() != instance.GetGraphicsQueueFamilyIndex()
                    ? "a separate copy/compute engine"
                    : (instance.HasTransferQueue() ? "the transfer queue" : "the graphics queue"));
        }
    }
    const auto queue_families = instance.GetBufferQueueFamilies();
    const vk::BufferCreateInfo probe_ci = {
        .flags =
            vk::BufferCreateFlagBits::eSparseBinding | vk::BufferCreateFlagBits::eSparseResidency,
        .size = ARENA_PAGE_SIZE,
        .usage = ARENA_USAGE,
        .sharingMode =
            queue_families.size() > 1 ? vk::SharingMode::eConcurrent : vk::SharingMode::eExclusive,
        .queueFamilyIndexCount = static_cast<u32>(queue_families.size()),
        .pQueueFamilyIndices = queue_families.data(),
    };
    const vk::DeviceBufferMemoryRequirements req_info = {
        .pCreateInfo = &probe_ci,
    };
    const auto device = instance.GetDevice();
    const auto reqs = device.getBufferMemoryRequirements(req_info).memoryRequirements;
    block_size = Common::AlignUp(std::max<u64>(reqs.alignment, MIN_BLOCK_SIZE), reqs.alignment);
    ASSERT_MSG(std::popcount(block_size) == 1, "Sparse block size {} is not a power of 2",
               block_size);
    block_shift = std::bit_width(block_size) - 1;
    blocks_per_arena_page = ARENA_PAGE_SIZE / block_size;
    blocks_per_arena_page_shift = ARENA_PAGE_BITS - block_shift;
    ASSERT_MSG(block_shift <= USE_WINDOW_BITS, "Unexpected sparse block size {:#x}", block_size);
    arena_last_used.resize(u64{1} << (ADDRESS_SPACE_BITS - USE_WINDOW_BITS));
    arena_memory_type_index =
        FindMemoryType(instance.GetMemoryProperties(), vk::MemoryPropertyFlagBits::eDeviceLocal,
                       reqs.memoryTypeBits)
            .value();
    // nhlport: the memory types to take when that one is full, the other video memory first.
    const char* fallback = std::getenv("NHLPORT_ARENA_FALLBACK");
    if (!(fallback && fallback[0] == '0')) {
        const auto& props = instance.GetMemoryProperties();
        for (const bool want_local : {true, false}) {
            for (u32 i = 0; i < props.memoryTypeCount; ++i) {
                const bool local = static_cast<bool>(props.memoryTypes[i].propertyFlags &
                                                     vk::MemoryPropertyFlagBits::eDeviceLocal);
                if (i != arena_memory_type_index && ((reqs.memoryTypeBits >> i) & 1) != 0 &&
                    local == want_local) {
                    arena_fallback_types.push_back(i);
                }
            }
        }
        if (const char* env = std::getenv("NHLPORT_ARENA_VRAM_LIMIT_MB")) {
            arena_device_limit = std::strtoull(env, nullptr, 10) * 1_MB;
        }
        LOG_INFO(Render, "buffer arena: memory type {}, {} types to fall back to, limit {} MB",
                 arena_memory_type_index, arena_fallback_types.size(), arena_device_limit / 1_MB);
    }

    const u64 bda_pagetable_size =
        (blocks_per_arena_page * NUM_ARENA_PAGES) * sizeof(vk::DeviceAddress);
    fault_manager = std::make_unique<FaultManager>(instance, scheduler, *this, block_shift,
                                                   blocks_per_arena_page * NUM_ARENA_PAGES);
    bda_pagetable_buffer = std::make_unique<Buffer>(
        instance, 0, bda_pagetable_size, MemoryType::DeviceLocal, "BDA Page Table Buffer");
    runtime.FillBuffer(bda_pagetable_buffer.get(), 0u, bda_pagetable_size, 0u);
}

BufferCache::~BufferCache() = default;

void BufferCache::TickFrame() {
    if (std::exchange(fault_process_pending, false)) {
        fault_manager->ProcessFaultBuffer();
    }
    ++frame_counter;
    ReclaimArena();
}

void BufferCache::TouchArena(u64 first_block, u64 last_block) {
    const u32 shift = USE_WINDOW_BITS - block_shift;
    for (u64 window = first_block >> shift; window <= last_block >> shift; ++window) {
        arena_last_used[window] = frame_counter;
    }
}

// nhlport: guest memory the GPU reads or writes as a buffer is mirrored in the sparse arena.
// Upstream allocates that mirror on first use and never frees it, so it grows with every asset
// address a session touches. Blocks nobody used for a while whose newest data is in guest memory
// are unbound and freed; the next use allocates and uploads them again.
void BufferCache::ReclaimArena() {
    static constexpr u32 INTERVAL = 32;
    static constexpr u32 IDLE_FRAMES = 1800;
    static constexpr size_t MAX_CHECKS = 512;
    static constexpr size_t MAX_FREES = 64;
    if (!VramReclaim::Enabled(VramReclaim::Arena) || dma_used || frame_counter <= IDLE_FRAMES ||
        frame_counter < next_reclaim_frame || arena_allocations.empty() ||
        !instance.CanReportMemoryUsage()) {
        return;
    }
    // Binds that wait for a submission (new blocks, an arena migration) may name the ranges freed
    // here, and the order of binds inside one batch is not defined. Try again next frame.
    if (!pending_binds.empty()) {
        return;
    }
    next_reclaim_frame = frame_counter + INTERVAL;
    if (instance.GetDeviceMemoryUsage() < instance.GetTotalMemoryBudget() * 6 / 10) {
        return;
    }
    const u32 shift = USE_WINDOW_BITS - block_shift;
    u64 gpu_owned_bytes = 0;
    size_t num_frees = 0;
    const size_t num_checks = std::min(MAX_CHECKS, arena_allocations.size());
    for (size_t i = 0; i < num_checks && num_frees < MAX_FREES; ++i) {
        if (reclaim_cursor >= arena_allocations.size()) {
            reclaim_cursor = 0;
        }
        auto& allocation = arena_allocations[reclaim_cursor];
        bool idle = true;
        bool gpu_owned = false;
        for (const auto& range : allocation.ranges) {
            for (u64 window = range.start >> shift; window <= (range.end - 1) >> shift; ++window) {
                idle &= frame_counter - arena_last_used[window] > IDLE_FRAMES;
            }
            const VAddr address = range.start << block_shift;
            const u64 size = (range.end - range.start) << block_shift;
            gpu_owned |= idle && (IsRegionGpuModified(address, size) ||
                                  gpu_modified_ranges.Intersects(address, size));
        }
        if (!idle || gpu_owned) {
            gpu_owned_bytes += idle ? allocation.size : 0;
            ++reclaim_cursor;
            continue;
        }
        for (const auto& range : allocation.ranges) {
            const VAddr address = range.start << block_shift;
            const u64 size = (range.end - range.start) << block_shift;
            const auto* arena = address_space[address >> ARENA_PAGE_BITS];
            // The next use has to upload the range from guest memory again.
            memory_tracker->MarkRegionAsCpuModified(address, size);
            resident_ranges.Remove(range.start, range.end);
            BindsForArena(arena)->binds.push_back(vk::SparseMemoryBind{
                .resourceOffset = arena->Offset(address),
                .size = size,
            });
            runtime.FillBuffer(bda_pagetable_buffer.get(), range.start * sizeof(vk::DeviceAddress),
                               (range.end - range.start) * sizeof(vk::DeviceAddress), 0u);
        }
        // Runs once the submission that waits for the unbind has completed.
        scheduler.DeferOperation([device = instance.GetDevice(), memory = allocation.memory] {
            device.freeMemory(memory);
        });
        (allocation.device_local ? arena_device_bytes : arena_host_bytes) -= allocation.size;
        VramReclaim::arena_freed_bytes.fetch_add(allocation.size, std::memory_order_relaxed);
        VramReclaim::arena_bytes.fetch_sub(allocation.size, std::memory_order_relaxed);
        VramReclaim::arena_allocations.fetch_sub(1, std::memory_order_relaxed);
        if (reclaim_cursor + 1 != arena_allocations.size()) {
            allocation = std::move(arena_allocations.back());
        }
        arena_allocations.pop_back();
        ++num_frees;
    }
    VramReclaim::arena_gpu_owned_bytes.store(gpu_owned_bytes, std::memory_order_relaxed);
    if (num_frees != 0) {
        // From this submission on, later bind batches must be ordered after it (and after each
        // other); before this the wait chain in SubmitPendingArenaBinds was off.
        arena_unbind_queued.store(true, std::memory_order_release);
        // Submit now: one sparse bind batch must not hold an unbind and a new bind of one range.
        Vulkan::SubmitInfo info{};
        scheduler.Flush(info);
    }
}

void BufferCache::InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks) {
    if (VideoCore::Perf::draw_trace.load(std::memory_order_relaxed)) {
        VideoCore::Perf::DrawLog(fmt::format(
            "buf-inval f{} addr {:#x} size {:#x} gpumod {} thread {}",
            VideoCore::Perf::gpu_frame.load(std::memory_order_relaxed), device_addr, size,
            IsRegionGpuModified(device_addr, size) ? 1 : 0, Common::GetCurrentThreadName()));
    }
    memory_tracker->InvalidateRegion(device_addr, size, [this, device_addr, size, assume_locks] {
        ReadMemory(device_addr, size, true, assume_locks);
    });
}

void BufferCache::UnmarkRegionAsGpuModified(VAddr device_addr, u64 size, bool is_write) {
    memory_tracker->UnmarkRegionAsGpuModified(device_addr, size, is_write);
    gpu_modified_ranges.Subtract(device_addr, size);
}

void BufferCache::ReadMemory(VAddr device_addr, u64 size, bool is_write, bool assume_locks) {
    // nhlport: which guest regions force GPU->CPU readbacks (first 40, then every 1000th)
    {
        static std::atomic<u64> count{0};
        const u64 n = count.fetch_add(1, std::memory_order_relaxed);
        if (n < 40 || n % 1000 == 0) {
            LOG_INFO(Render, "readback #{}: addr {:#x} size {:#x} {} thread {} pm4 {:#x}", n, device_addr,
                     size, is_write ? "cpu-write" : "cpu-read", Common::GetCurrentThreadName(),
                     VideoCore::Perf::current_pm4);
        }
    }
    (is_write ? Diag::C::readback_cpu_write : Diag::C::readback_cpu_read)
        .fetch_add(1, std::memory_order_relaxed);
    const auto flush_request = [this, device_addr, size, is_write] {
        const u32 first_block = device_addr >> block_shift;
        const u32 last_block = (device_addr + size - 1) >> block_shift;
        const auto* arena = GetArena(first_block, last_block);

        // GPU-modified ranges come as many small scattered islands,
        // so the download is widened to a window around the request
        constexpr u64 WindowSize = 512_KB;
        const VAddr arena_end = arena->cpu_addr + arena->size_bytes;
        const VAddr window_start =
            std::max<VAddr>(Common::AlignDown(device_addr, WindowSize), arena->cpu_addr);
        const VAddr window_end = std::min<VAddr>(
            std::max<VAddr>(window_start + WindowSize, device_addr + size), arena_end);
        DownloadMemory(arena, window_start, window_end - window_start);
        if (is_write) {
            memory_tracker->MarkRegionAsCpuModified(device_addr, size);
        }
    };
    if (assume_locks) {
        flush_request();
    } else {
        liverpool->SendCommand<true>(std::move(flush_request));
    }
}

void BufferCache::ReadEdgeImagePages(const Image& image) {
    // May happen that after downloading the image and invalidating region,
    // that there were GPU modified ranges that are lost due to CPU reuploading.
    // This doesn't change tracker state and it is expected to call DownloadImageMemory after this.
    const VAddr image_addr = image.info.guest_address;
    const u64 image_size = image.info.guest_size;
    const VAddr image_end = image_addr + image_size;
    const VAddr page_start = PageManager::GetPageAddr(image_addr);
    const VAddr page_end = PageManager::GetNextPageAddr(image_end - 1);
    boost::container::small_vector<vk::BufferCopy, 2> copies;
    u64 total_size_bytes = 0;
    const auto [buffer, offset] = ObtainBuffer(page_start, page_end - page_start, false);
    const auto add_download = [&](VAddr start, VAddr end) {
        const u64 new_offset = start - buffer->CpuAddr();
        const u64 new_size = end - start;
        copies.push_back(vk::BufferCopy{
            .srcOffset = new_offset,
            .dstOffset = total_size_bytes,
            .size = new_size,
        });
        // Align up to avoid cache conflicts
        constexpr u64 align = 64ULL;
        constexpr u64 mask = ~(align - 1ULL);
        total_size_bytes += (new_size + align - 1) & mask;
    };
    gpu_modified_ranges.ForEachInRange(page_start, image_addr - page_start, add_download);
    gpu_modified_ranges.ForEachInRange(image_end, page_end - image_end, add_download);
    gpu_modified_ranges.Subtract(page_start, page_end - page_start);
    if (total_size_bytes == 0) {
        return;
    }
    const auto download =
        staging_pool.Request(total_size_bytes, VideoCore::MemoryType::HostCached, 16, true);
    for (auto& copy : copies) {
        copy.dstOffset += download.offset;
    }
    scheduler.EndRendering();
    runtime.CopyBuffer(buffer, download.buffer, copies);
    scheduler.DeferOperation(
        [this, base = buffer->CpuAddr(), download, copies = std::move(copies)]() {
            download.Invalidate();
            for (const auto& copy : copies) {
                const VAddr copy_device_addr = base + copy.srcOffset;
                const u64 dst_offset = copy.dstOffset - download.offset;
                memory->TryWriteBacking(std::bit_cast<u8*>(copy_device_addr),
                                        download.mapped + dst_offset, copy.size);
            }
            staging_pool.FreeDeferred(download);
        });
}

bool BufferCache::InlineData(VAddr address, const void* data, u32 num_bytes) {
    if (address % 4 != 0 || num_bytes % 4 != 0 || num_bytes == 0 || num_bytes > 65536) {
        return false;
    }
    // Labels outside the guest mappings (e.g. emulator-side addresses above the GPU range) keep
    // the plain store; TryWriteBacking asserts on them.
    if (!memory->IsValidGpuMapping(address, num_bytes) || !memory->IsValidMapping(address, num_bytes)) {
        return false;
    }
    if (!memory->TryWriteBacking(std::bit_cast<void*>(address), data, num_bytes)) {
        return false;
    }
    if (IsRegionGpuModified(address, num_bytes)) {
        // The GPU copy is authoritative; patch it so shaders and later readbacks see the write.
        const auto [buffer, offset] = ObtainBuffer(address, num_bytes, true);
        runtime.InlineData(buffer, offset, data, num_bytes);
        return true;
    }
    // nhlport: a resident GPU copy gets the value as well instead of marking the page
    // CPU-modified. The next upload of a CPU-modified page copies the whole host page over
    // GPU-written ranges that share it, and unlike a guest write this path has no readback first:
    // NHL 24 keeps its fence labels next to the tile counters and indirect dispatch arguments of
    // the deferred lighting, which lost tile columns (black rectangles) in cutscenes whenever the
    // dynamic resolution changed between frames.
    const u64 first_block = address >> block_shift;
    const u64 last_block = (address + num_bytes - 1) >> block_shift;
    bool resident = true;
    resident_ranges.ForEachGap(first_block, last_block + 1, [&](u64, u64) { resident = false; });
    if (!resident) {
        memory_tracker->MarkRegionAsCpuModified(address, num_bytes);
        if (VideoCore::Perf::draw_trace.load(std::memory_order_relaxed)) {
            VideoCore::Perf::DrawLog(fmt::format(
                "inline f{} addr {:#x} size {} not-resident cpu-marked",
                VideoCore::Perf::gpu_frame.load(std::memory_order_relaxed), address, num_bytes));
        }
        return true;
    }
    const auto* arena = GetArena(first_block, last_block);
    TouchArena(first_block, last_block);
    runtime.InlineData(arena, arena->Offset(address), data, num_bytes);
    if (VideoCore::Perf::draw_trace.load(std::memory_order_relaxed)) {
        VideoCore::Perf::DrawLog(fmt::format("inline f{} addr {:#x} size {} gpu-patched",
                                             VideoCore::Perf::gpu_frame.load(std::memory_order_relaxed),
                                             address, num_bytes));
    }
    return true;
}

void BufferCache::NoteGpuWrite(VAddr device_addr, u64 size) {
    const u64 tick = scheduler.CurrentTick();
    const u64 first = device_addr >> WRITE_TICK_WINDOW_BITS;
    const u64 last = (device_addr + size - 1) >> WRITE_TICK_WINDOW_BITS;
    for (u64 w = first; w <= last; ++w) {
        gpu_write_ticks[w] = tick;
    }
}

void BufferCache::DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size) {
    boost::container::small_vector<vk::BufferCopy, 1> copies;
    u64 total_size_bytes = 0;
    const VAddr arena_base = arena->cpu_addr;
    memory_tracker->ForEachDownloadRange<false>(device_addr, size, [&](u64 address, u64 size) {
        const auto add_download = [&](VAddr start, VAddr end) {
            const u64 new_offset = start - arena_base;
            const u64 new_size = end - start;
            copies.push_back(vk::BufferCopy{
                .srcOffset = new_offset,
                .dstOffset = total_size_bytes,
                .size = new_size,
            });
            // Align up to avoid cache conflicts
            constexpr u64 align = 64ULL;
            constexpr u64 mask = ~(align - 1ULL);
            total_size_bytes += (new_size + align - 1) & mask;
        };
        gpu_modified_ranges.ForEachInRange(address, size, add_download);
        gpu_modified_ranges.Subtract(address, size);
    });
    // nhlport: the submission that has to be complete before the copy may read the data.
    u64 max_tick = 0;
    bool ticks_known = true;
    for (const auto& copy : copies) {
        const VAddr start = arena_base + copy.srcOffset;
        const u64 first = start >> WRITE_TICK_WINDOW_BITS;
        const u64 last = (start + copy.size - 1) >> WRITE_TICK_WINDOW_BITS;
        for (u64 w = first; w <= last; ++w) {
            const auto it = gpu_write_ticks.find(w);
            if (it == gpu_write_ticks.end()) {
                ticks_known = false;
            } else {
                max_tick = std::max(max_tick, it->second);
            }
        }
    }
    if (ticks_known) {
        VideoCore::Perf::readback_tick_known.fetch_add(1, std::memory_order_relaxed);
        if (max_tick < scheduler.CurrentTick()) {
            VideoCore::Perf::readback_tick_old.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (total_size_bytes == 0) {
        return;
    }
    const auto download = staging_pool.Request(total_size_bytes, VideoCore::MemoryType::HostCached);
    for (auto& copy : copies) {
        copy.dstOffset += download.offset;
    }
    VideoCore::Perf::readback_calls.fetch_add(1, std::memory_order_relaxed);
    VideoCore::Perf::readback_bytes.fetch_add(total_size_bytes, std::memory_order_relaxed);
    if (VideoCore::Perf::draw_trace.load(std::memory_order_relaxed)) {
        std::string ranges;
        for (size_t i = 0; i < copies.size() && i < 8; ++i) {
            ranges += fmt::format(" [{:#x}+{:#x}]", arena_base + copies[i].srcOffset, copies[i].size);
        }
        VideoCore::Perf::DrawLog(fmt::format(
            "readback f{} window {:#x}+{:#x} ranges {} bytes {} max_tick {} known {} current {} thread {}:{}",
            VideoCore::Perf::gpu_frame.load(std::memory_order_relaxed), device_addr, size,
            copies.size(), total_size_bytes, max_tick, ticks_known ? 1 : 0, scheduler.CurrentTick(),
            Common::GetCurrentThreadName(), ranges));
    }
    // nhlport: which GPU-written ranges a readback actually downloads (first 40, then every 500th)
    {
        static std::atomic<u64> count{0};
        const u64 n = count.fetch_add(1, std::memory_order_relaxed);
        if (n < 40 || n % 500 == 0) {
            std::string ranges;
            for (size_t i = 0; i < copies.size() && i < 6; ++i) {
                ranges += fmt::format(" [{:#x}+{:#x}]", arena_base + copies[i].srcOffset, copies[i].size);
            }
            LOG_INFO(Render, "readback ranges #{}: window {:#x}+{:#x} -> {} ranges, {} bytes:{}{}", n, device_addr,
                     size, copies.size(), total_size_bytes, ranges, copies.size() > 6 ? " ..." : "");
        }
    }
    if (transfer_readbacks) {
        // Writes still sitting in the open command buffer must be submitted first; their
        // submission signals CurrentTick(). Anything older is already in flight or done.
        if (!ticks_known || max_tick >= scheduler.CurrentTick()) {
            max_tick = scheduler.CurrentTick();
            Vulkan::SubmitInfo info{};
            scheduler.Flush(info);
        }
        const auto reset_result = transfer_cmdbuf.reset();
        ASSERT(reset_result == vk::Result::eSuccess);
        const vk::CommandBufferBeginInfo begin_info = {
            .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
        };
        const auto begin_result = transfer_cmdbuf.begin(begin_info);
        ASSERT(begin_result == vk::Result::eSuccess);
        transfer_cmdbuf.copyBuffer(arena->Handle(), download.buffer->Handle(), copies);
        const auto end_result = transfer_cmdbuf.end();
        ASSERT(end_result == vk::Result::eSuccess);

        const u64 signal_value = transfer_semaphore.NextTick();
        const vk::Semaphore wait_sem = scheduler.GetWorkSemaphore()->Handle();
        const vk::Semaphore signal_sem = transfer_semaphore.Handle();
        const vk::PipelineStageFlags wait_stage = vk::PipelineStageFlagBits::eTransfer;
        const vk::TimelineSemaphoreSubmitInfo timeline_si = {
            .waitSemaphoreValueCount = 1,
            .pWaitSemaphoreValues = &max_tick,
            .signalSemaphoreValueCount = 1,
            .pSignalSemaphoreValues = &signal_value,
        };
        const vk::SubmitInfo submit_info = {
            .pNext = &timeline_si,
            .waitSemaphoreCount = 1,
            .pWaitSemaphores = &wait_sem,
            .pWaitDstStageMask = &wait_stage,
            .commandBufferCount = 1,
            .pCommandBuffers = &transfer_cmdbuf,
            .signalSemaphoreCount = 1,
            .pSignalSemaphores = &signal_sem,
        };
        {
            std::scoped_lock lk{Vulkan::Scheduler::submit_mutex};
            const auto submit_result = instance.GetTransferQueue().submit(submit_info);
            ASSERT_MSG(submit_result == vk::Result::eSuccess, "Readback submit failed: {}",
                       vk::to_string(submit_result));
        }
        VideoCore::Perf::gpu_waits.fetch_add(1, std::memory_order_relaxed);
        const auto wait_start = std::chrono::steady_clock::now();
        transfer_semaphore.Wait(signal_value);
        const auto waited_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - wait_start)
                                   .count();
        VideoCore::Perf::gpu_stall_ns.fetch_add(waited_ns, std::memory_order_relaxed);
        Diag::C::readback_wait_ns.fetch_add(static_cast<u64>(waited_ns), std::memory_order_relaxed);
        if (waited_ns > 1000000000LL) {
            LOG_WARNING(Render, "readback waited {} ms: graphics tick {} (current {}, known {}), "
                                "transfer value {} (known {}), {} ranges {} bytes, window {:#x}",
                        waited_ns / 1000000, max_tick, scheduler.CurrentTick(),
                        scheduler.GetWorkSemaphore()->KnownGpuTick(), signal_value,
                        transfer_semaphore.KnownGpuTick(), copies.size(), total_size_bytes,
                        device_addr);
        }
    } else {
        runtime.CopyBuffer(arena, download.buffer, copies);
        const auto finish_start = std::chrono::steady_clock::now();
        scheduler.Finish();
        Diag::C::readback_wait_ns.fetch_add(
            static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - finish_start)
                                 .count()),
            std::memory_order_relaxed);
    }

    download.buffer->Invalidate(download.offset, download.size);
    for (const auto& copy : copies) {
        auto* dst_addr = std::bit_cast<u8*>(arena_base + copy.srcOffset);
        memory->TryWriteBacking(dst_addr, download.mapped + (copy.dstOffset - download.offset),
                                copy.size);
    }
    memory_tracker->UnmarkRegionAsGpuModified(device_addr, size, false);
}

std::pair<const Buffer*, u64> BufferCache::ObtainBuffer(VAddr device_addr, u32 size,
                                                        bool is_written, bool is_texel_buffer) {
    // For read-only buffers use device local stream buffer to reduce renderpass breaks.
    if (!is_written && size <= STREAM_THRESHOLD && !IsRegionGpuModified(device_addr, size)) {
        const auto [data, offset] = stream_buffer.Map(size, instance.UniformMinAlignment());
        memory->CopySparseMemory(device_addr, data, size);
        stream_buffer.Commit();
        return {&stream_buffer, offset};
    }
    const u64 first_block = device_addr >> block_shift;
    const u64 last_block = (device_addr + size - 1) >> block_shift;
    const auto* arena = GetArena(first_block, last_block);
    EnsureResident(arena, first_block, last_block);
    if (is_written) {
        texture_cache.MarkAsMaybeGpuDirty(device_addr, size);
    }
    SynchronizeMemory(arena, device_addr, size, is_written, is_texel_buffer);
    if (is_written) {
        gpu_modified_ranges.Add(device_addr, size);
        NoteGpuWrite(device_addr, size);
    }
    return {arena, arena->Offset(device_addr)};
}

// nhlport smooth pack, job 2: a texture of 1 MB or more is copied from game memory with a few
// helper threads beside the drawing thread (Common::ParallelCopy). Same bytes, same order of work
// on the GPU; only the time the drawing thread spends copying changes. On since the test game of
// 2 January 2027: a third less copying time in the frames of a puck drop (7.6 against 11.3 ms per
// 100 MB). NHLPORT_TC_PARALLEL_COPY=0 turns it off; it may take part in an NHLPORT_AB test.
static bool ParallelCopyOn() {
    static const int slot = AbSwitch::Slot("NHLPORT_TC_PARALLEL_COPY");
    static const bool own = [] {
        const char* env = std::getenv("NHLPORT_TC_PARALLEL_COPY");
        return !(env && env[0] == '0');
    }();
    return AbSwitch::On(slot, own);
}

std::pair<const Buffer*, u64> BufferCache::ObtainBufferForImage(VAddr device_addr, u32 size) {
    if (IsRegionGpuModified(device_addr, size)) {
        return ObtainBuffer(device_addr, size, false);
    }
    const auto staging = staging_pool.Request(size, VideoCore::MemoryType::HostUncached,
                                              instance.StorageMinAlignment());
    if (staging.size >= (1u << 20) && ParallelCopyOn()) {
        auto* const dest = staging.mapped;
        Common::ParallelCopy::Run(staging.size, 16_KB, [&](u64 begin, u64 end) {
            memory->CopySparseMemory(device_addr + begin, dest + begin, end - begin);
        });
    } else {
        memory->CopySparseMemory(device_addr, staging.mapped, staging.size);
    }
    staging.Flush();
    return {staging.buffer, staging.offset};
}

bool BufferCache::IsRegionCpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionCpuModified(addr, size);
}

bool BufferCache::IsRegionGpuModified(VAddr addr, size_t size) {
    return memory_tracker->IsRegionGpuModified(addr, size);
}

void BufferCache::SynchronizeDmaBuffers() {
    dma_used = true;
    fault_process_pending = true;
    for (const auto& range : resident_ranges) {
        const u64 page = range.start >> (ARENA_PAGE_BITS - block_shift);
        const VAddr device_addr = range.start << block_shift;
        const u64 size = (range.end - range.start) << block_shift;
        SynchronizeMemory(address_space[page], device_addr, size, false, false);
    }
}

const Buffer* BufferCache::GetArena(u64 first_block, u64 last_block) {
    const u64 first_page = first_block >> blocks_per_arena_page_shift;
    const u64 last_page = last_block >> blocks_per_arena_page_shift;
    ASSERT_MSG(last_page - first_page <= 1,
               "Buffer request cannot span more than two VA arena pages");

    const auto* first_arena = address_space[first_page];
    const auto* last_arena = address_space[last_page];
    if (first_arena == last_arena) {
        if (!first_arena) {
            const u64 base_block = Common::AlignDownPow2<u64>(first_block, blocks_per_arena_page);
            const u64 num_pages = last_page - first_page + 1;
            const auto* new_arena =
                &arenas.emplace_back(instance, base_block << block_shift,
                                     num_pages << ARENA_PAGE_BITS, MemoryType::Sparse);
            address_space[first_page] = new_arena;
            address_space[last_page] = new_arena;
        }
        return address_space[first_page];
    }

    LOG_WARNING(Render, "Migrating arena");

    const u64 first_addr = first_arena ? first_arena->cpu_addr : (first_page << ARENA_PAGE_BITS);
    const u64 first_size = first_arena ? first_arena->size_bytes : ARENA_PAGE_SIZE;
    const u64 last_size = last_arena ? last_arena->size_bytes : ARENA_PAGE_SIZE;

    const u64 base_block = first_addr >> block_shift;
    const u64 total_size = first_size + last_size;
    const u64 end_block = (first_addr + total_size) >> block_shift;
    auto* new_arena = &arenas.emplace_back(instance, first_addr, total_size, MemoryType::Sparse);
    auto* bind = BindsForArena(new_arena);
    resident_ranges.ForEachInRange(base_block, end_block, [&](const Backing& backing) {
        const u64 start = std::max(base_block, backing.start);
        const u64 end = std::min(end_block, backing.end);
        bind->binds.push_back(vk::SparseMemoryBind{
            .resourceOffset = (start - base_block) << block_shift,
            .size = (end - start) << block_shift,
            .memory = backing.memory,
            .memoryOffset = (backing.offset + start - backing.start) << block_shift,
        });
    });

    u64 base_page = first_addr >> ARENA_PAGE_BITS;
    for (u32 page = 0; page < (first_size >> ARENA_PAGE_BITS); ++page) {
        address_space[base_page + page] = new_arena;
    }
    base_page = last_page;
    for (u32 page = 0; page < (last_size >> ARENA_PAGE_BITS); ++page) {
        address_space[base_page + page] = new_arena;
    }
    return new_arena;
}

static double MsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// nhlport: binding memory to the sparse arena is a suspect for the long freezes when a scene
// changes (the first face-off). Logs each batch that took long, and how: allocating, the call
// itself, or its completion on the GPU. Completion is seen at the next submission, so that time
// is an upper bound.
void BufferCache::ReportSlowBinds() {
    if (open_binds.empty()) {
        return;
    }
    const u64 done = instance.GetDevice().getSemaphoreCounterValue(memory_semaphore.Handle()).value;
    while (!open_binds.empty() && open_binds.front().tick <= done) {
        const auto& b = open_binds.front();
        const double done_ms = MsSince(b.queued_at);
        if (b.alloc_ms > 20.0 || b.call_ms > 20.0 || done_ms > 100.0) {
            Diag::Eventf("arena-bind",
                         "{:.1f} MB in {} allocations: allocate {:.1f} ms, bind call {:.1f} ms, seen done after {:.1f} ms",
                         b.bytes / 1048576.0, b.allocations, b.alloc_ms, b.call_ms, done_ms);
        }
        open_binds.pop_front();
    }
}

void BufferCache::EnsureResident(const Buffer* arena, u64 first_block, u64 last_block) {
    TouchArena(first_block, last_block);
    u32 resident_blocks{};
    IntervalList bind_ranges;
    resident_ranges.ForEachGap(first_block, last_block + 1, [&](u64 start, u64 end) {
        resident_blocks += end - start;
        bind_ranges.Add({start, end});
    });

    if (bind_ranges.Empty()) {
        return;
    }

    const u64 alloc_size = u64{resident_blocks} << block_shift;
    bool device_local = true;
    const auto alloc_start = std::chrono::steady_clock::now();
    const auto device_memory = AllocateArenaMemory(alloc_size, device_local);
    bind_stats.alloc_ms += MsSince(alloc_start);
    bind_stats.bytes += alloc_size;
    ++bind_stats.allocations;
    if (VramReclaim::Enabled(VramReclaim::Arena)) {
        auto& allocation =
            arena_allocations.emplace_back(
                ArenaAllocation{device_memory, alloc_size, device_local, {}});
        for (const auto& range : bind_ranges) {
            allocation.ranges.push_back(range);
        }
        VramReclaim::arena_bytes.fetch_add(alloc_size, std::memory_order_relaxed);
        VramReclaim::arena_allocations.fetch_add(1, std::memory_order_relaxed);
    }

    boost::container::small_vector<vk::BufferCopy, 8> copies;
    const auto staging =
        staging_pool.Request(resident_blocks * sizeof(vk::DeviceAddress), MemoryType::HostUncached);

    u64 memory_offset{};
    ArenaBinds* binds = BindsForArena(arena);
    auto* bda_addrs = reinterpret_cast<vk::DeviceAddress*>(staging.mapped);
    u64 offset = staging.offset;
    for (const auto& range : bind_ranges) {
        Backing backing;
        backing.start = range.start;
        backing.end = range.end;
        backing.memory = device_memory;
        backing.offset = memory_offset >> block_shift;
        resident_ranges.Add(backing);

        LOG_DEBUG(Render, "Making range start={}, end={} resident", backing.start, backing.end);

        const auto& bind = binds->binds.emplace_back(vk::SparseMemoryBind{
            .resourceOffset = (range.start << block_shift) - arena->cpu_addr,
            .size = (range.end - range.start) << block_shift,
            .memory = device_memory,
            .memoryOffset = memory_offset,
        });
        memory_offset += bind.size;

        for (u32 block = 0; block < bind.size; block += block_size) {
            *(bda_addrs++) = arena->BufferDeviceAddress() + bind.resourceOffset + block;
        }
        const u64 copy_size = (backing.end - backing.start) * sizeof(vk::DeviceAddress);
        copies.emplace_back(offset, backing.start * sizeof(vk::DeviceAddress), copy_size);
        offset += copy_size;
    }

    staging.Flush();
    runtime.CopyBuffer(staging.buffer, bda_pagetable_buffer.get(), copies);
}

vk::DeviceMemory BufferCache::AllocateArenaMemory(u64 size, bool& device_local) {
    const vk::MemoryAllocateFlagsInfo alloc_flags = {
        .flags = vk::MemoryAllocateFlagBits::eDeviceAddress,
    };
    vk::MemoryAllocateInfo alloc_info = {
        .pNext = &alloc_flags,
        .allocationSize = size,
        .memoryTypeIndex = arena_memory_type_index,
    };
    const auto device = instance.GetDevice();
    device_local = true;
    if (arena_fallback_types.empty()) {
        const auto memory = Vulkan::Check(device.allocateMemory(alloc_info));
        arena_device_bytes += size;
        return memory;
    }
    // Once video memory is full, only every 32nd request tries it again: a request that fails can
    // be slow while the driver looks for memory to give up. Nothing is freed here: an image that
    // the draw being prepared uses could be among it. The texture cache frees by itself.
    const bool over_limit =
        arena_device_limit != 0 && arena_device_bytes + size > arena_device_limit;
    const bool try_device = !over_limit && (arena_device_skips == 0 || --arena_device_skips == 0);
    vk::Result last_result = vk::Result::eErrorOutOfDeviceMemory;
    if (try_device) {
        const auto [result, memory] = device.allocateMemory(alloc_info);
        if (result == vk::Result::eSuccess) {
            arena_device_bytes += size;
            return memory;
        }
        last_result = result;
        arena_device_skips = 32;
    }
    for (const u32 type : arena_fallback_types) {
        const bool local =
            static_cast<bool>(instance.GetMemoryProperties().memoryTypes[type].propertyFlags &
                              vk::MemoryPropertyFlagBits::eDeviceLocal);
        if (local && !try_device) {
            continue;
        }
        alloc_info.memoryTypeIndex = type;
        const auto [result, memory] = device.allocateMemory(alloc_info);
        if (result != vk::Result::eSuccess) {
            last_result = result;
            continue;
        }
        u64& bytes = local ? arena_device_bytes : arena_host_bytes;
        const bool crossed = bytes == 0 || (bytes >> 28) != ((bytes + size) >> 28);
        bytes += size;
        if (crossed) { // the first time, then every 256 MB
            LOG_WARNING(Render,
                        "buffer arena: video memory is full, {} KB placed in memory type {} ({} MB "
                        "on the card, {} MB in system memory)",
                        size >> 10, type, arena_device_bytes >> 20, arena_host_bytes >> 20);
        }
        device_local = local;
        return memory;
    }
    ASSERT_MSG(false,
               "Out of memory for game buffers: {} ({} MB on the card, {} MB in system memory, "
               "request {} KB)",
               vk::to_string(last_result), arena_device_bytes >> 20, arena_host_bytes >> 20,
               size >> 10);
    return {};
}

bool BufferCache::SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size,
                                    bool is_written, bool is_texel_buffer) {
    boost::container::small_vector<vk::BufferCopy, 4> copies;
    size_t total_size_bytes{};
    memory_tracker->ForEachUploadRange(device_addr, size, is_written, [&](u64 addr, u64 size) {
        copies.emplace_back(total_size_bytes, addr, size);
        total_size_bytes += size;
        if (VideoCore::Perf::draw_trace.load(std::memory_order_relaxed)) {
            // nhlport trace: a host page copied over ranges the GPU wrote ("clobber")
            gpu_modified_ranges.ForEachInRange(addr, size, [&](VAddr start, VAddr end) {
                VideoCore::Perf::DrawLog(fmt::format(
                    "clobber f{} req {:#x}+{:#x} {} upload {:#x}+{:#x} over gpu {:#x}+{:#x} thread {}",
                    VideoCore::Perf::gpu_frame.load(std::memory_order_relaxed), device_addr, size,
                    is_written ? "w" : "r", addr, size, start, end - start,
                    Common::GetCurrentThreadName()));
            });
        }
    });
    if (!copies.empty()) {
        const auto staging = staging_pool.Request(total_size_bytes, MemoryType::HostUncached);
        for (auto& copy : copies) {
            memory->CopySparseMemory(copy.dstOffset, staging.mapped + copy.srcOffset, copy.size);
            copy.srcOffset += staging.offset;
            copy.dstOffset -= arena->cpu_addr;
        }
        staging.Flush();
        runtime.CopyBuffer(staging.buffer, arena, copies);
    }
    if (is_texel_buffer && !is_written) {
        return SynchronizeMemoryFromImage(arena, device_addr, size);
    }
    return false;
}

bool BufferCache::SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size) {
    if (auto type = texture_cache.IsMeta(device_addr)) {
        if (*type == TextureCache::MetaType::HTile) {
            static constexpr u32 ZmaskUncompressed = 0xf;
            runtime.FillBuffer(arena, arena->Offset(device_addr), size, ZmaskUncompressed);
            return true;
        } else if (*type == TextureCache::MetaType::CMask) {
            // nhlport: NHL 24 (Frostbite) reads colour-buffer CMASK surfaces from compute
            // shaders. The emulator applies fast clears to the image itself, so the metadata it
            // hands out mirrors the tracked state: while the surface is fast-cleared every 4-bit
            // tile entry reads 0x0 ("cleared"), otherwise 0xF ("fully expanded"), the counterpart
            // of the HTile case above.
            const bool cleared = texture_cache.IsMetaCleared(device_addr, 0);
            const u32 cmask_fill = cleared ? 0u : 0xffffffffu;
            // The shader's buffer can reach past the CMASK of a small target; filling all of it
            // wrote over other GPU data behind it. NHLPORT_CMASK_LIMIT=0: fill all, as before.
            static const bool limit_fill = [] {
                const char* env = std::getenv("NHLPORT_CMASK_LIMIT");
                return !(env && env[0] == '0');
            }();
            const u64 bound = limit_fill ? texture_cache.CmaskUpperBound(device_addr) : 0;
            const u32 fill_size =
                bound != 0 ? static_cast<u32>(std::min<u64>(size, bound)) : size;
            runtime.FillBuffer(arena, arena->Offset(device_addr), fill_size, cmask_fill);
            // The game then treats every 4x4 block of the target as drawn (NHL 24 UI coverage
            // mask); remembered for the diagnostic log.
            if (!texture_cache.IsMetaShaderRead(device_addr)) {
                texture_cache.MarkMetaShaderRead(device_addr);
                LOG_INFO(Render_Vulkan, "CMASK {:#x} ({}) is read by a shader: {} of {} bytes filled",
                         device_addr, texture_cache.DescribeMeta(device_addr), fill_size, size);
            }
            return true;
        } else {
            LOG_WARNING(Render_Vulkan, "Unhandled metadata type {}", magic_enum::enum_name(*type));
        }
    }
    const ImageId image_id = texture_cache.FindImageFromRange(device_addr, size);
    if (!image_id) {
        return false;
    }
    Image& image = texture_cache.GetImage(image_id);
    const VAddr image_addr = image.info.guest_address;
    const VAddr image_end = image_addr + image.info.guest_size;
    // The image lookup works in 256-byte buckets, so a neighbouring texel buffer can hit an
    // image it does not touch. A view starting inside the image tiles the whole image in place.
    // NHL 24 sometimes reads a GPU-written surface as a texel buffer that starts a few bytes
    // inside it (seen: image + 0x10 and + 0x20, when a match loads); write the whole image back.
    if (device_addr < image_addr || device_addr >= image_end) {
        return false;
    }
    if (device_addr != image_addr) {
        static std::atomic<u32> logged{0};
        if (logged.fetch_add(1, std::memory_order_relaxed) < 20) {
            LOG_WARNING(Render_Vulkan,
                        "Texel buffer {:#x} starts inside image {:#x} ({}x{} {})", device_addr,
                        image_addr, image.info.size.width, image.info.size.height,
                        vk::to_string(image.info.pixel_format));
        }
        if (!arena->IsInBounds(image_addr, image.info.guest_size)) {
            return false;
        }
        EnsureResident(arena, image_addr >> block_shift, (image_end - 1) >> block_shift);
    }
    const u64 arena_offset = arena->Offset(image_addr);
    boost::container::small_vector<vk::BufferImageCopy, 8> buffer_copies;
    for (u32 mip = 0; mip < image.info.resources.levels; mip++) {
        const auto& mip_info = image.info.mips_layout[mip];
        const u32 width = std::max(image.info.size.width >> mip, 1u);
        const u32 height = std::max(image.info.size.height >> mip, 1u);
        const u32 depth = std::max(image.info.size.depth >> mip, 1u);
        if (arena_offset + mip_info.offset + mip_info.size > arena->size_bytes) {
            break;
        }
        buffer_copies.push_back(vk::BufferImageCopy{
            .bufferOffset = mip_info.offset,
            .bufferRowLength = mip_info.pitch,
            .bufferImageHeight = mip_info.height,
            .imageSubresource{
                .aspectMask = image.aspect_mask & ~vk::ImageAspectFlagBits::eStencil,
                .mipLevel = mip,
                .baseArrayLayer = 0,
                .layerCount = image.info.resources.layers,
            },
            .imageOffset = {0, 0, 0},
            .imageExtent = {width, height, depth},
        });
    }
    if (buffer_copies.empty()) {
        return false;
    }
    auto& tile_manager = texture_cache.GetTileManager();
    tile_manager.TileImage(image, buffer_copies, arena, arena_offset);
    return true;
}

void BufferCache::SubmitPendingArenaBinds(Vulkan::SubmitInfo& info) {
    ReportSlowBinds();
    if (pending_binds.empty()) {
        return;
    }

    std::vector<vk::SparseBufferMemoryBindInfo> buffer_binds;
    buffer_binds.reserve(pending_binds.size());

    for (const auto& binds : pending_binds) {
        buffer_binds.emplace_back(vk::SparseBufferMemoryBindInfo{
            .buffer = binds.arena->Handle(),
            .bindCount = static_cast<u32>(binds.binds.size()),
            .pBinds = binds.binds.data(),
        });
    }

    const u64 signal_tick = memory_semaphore.NextTick();
    const auto signal_sema = memory_semaphore.Handle();

    // nhlport: separate bind batches may complete out of order. Once the arena reclaim has queued
    // an unbind, an unbind and a later bind can name the same range, so each batch waits for the
    // previous one. Before the first queued unbind there is nothing to order and the wait chain
    // stays off (it would serialise every bind batch and the submissions behind it).
    const u64 wait_tick = signal_tick - 1;
    const u32 num_waits =
        arena_unbind_queued.load(std::memory_order_acquire) && wait_tick != 0 ? 1u : 0u;

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = num_waits,
        .pWaitSemaphoreValues = &wait_tick,
        .signalSemaphoreValueCount = 1u,
        .pSignalSemaphoreValues = &signal_tick,
    };

    const vk::BindSparseInfo sparse_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = num_waits,
        .pWaitSemaphores = &signal_sema,
        .bufferBindCount = static_cast<u32>(buffer_binds.size()),
        .pBufferBinds = buffer_binds.data(),
        .signalSemaphoreCount = 1u,
        .pSignalSemaphores = &signal_sema,
    };

    info.AddWait(signal_sema, signal_tick);
    const auto bind_start = std::chrono::steady_clock::now();
    auto submit_result = instance.GetGraphicsQueue().bindSparse(sparse_info);
    ASSERT_MSG(submit_result != vk::Result::eErrorDeviceLost, "Device lost during submit");
    if (Diag::Enabled() && open_binds.size() < 256) {
        bind_stats.call_ms = MsSince(bind_start);
        bind_stats.tick = signal_tick;
        bind_stats.queued_at = bind_start;
        open_binds.push_back(bind_stats);
    }
    bind_stats = {};

    pending_binds.clear();
}

} // namespace VideoCore
