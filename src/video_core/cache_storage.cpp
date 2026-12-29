// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/elf_info.h"
#include "common/io_file.h"
#include "common/polyfill_thread.h"
#include "common/thread.h"
#include "core/emulator_settings.h"

#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/host_passes/frame_gen.h"
#include "video_core/renderer_vulkan/host_passes/picture.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"

#include <miniz.h>

#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <queue>

namespace {

std::mutex submit_mutex{};
std::atomic<u32> num_requests{};
std::condition_variable_any request_cv{};
std::queue<std::packaged_task<void()>> req_queue{};
std::mutex m_request{};

mz_zip_archive zip_ar{};
bool ar_is_read_only{true};

} // namespace

namespace Storage {

void ProcessIO(const std::stop_token& stoken) {
    Common::SetCurrentThreadName("shadPS4:PipelineCacheIO");

    // Writes queued before Close() still go to disk: the loop only ends once the queue is empty.
    for (;;) {
        {
            std::unique_lock lk{submit_mutex};
            Common::CondvarWait(request_cv, lk, stoken, [&] { return num_requests != 0; });
        }

        if (stoken.stop_requested() && num_requests == 0) {
            break;
        }

        while (num_requests) {
            std::packaged_task<void()> request{};
            {
                std::scoped_lock lock{m_request};
                if (req_queue.empty()) {
                    continue;
                }
                request = std::move(req_queue.front());
                req_queue.pop();
            }

            if (request.valid()) {
                request();
                request.get_future().wait();
            }

            --num_requests;
        }
    }
}

constexpr std::string GetBlobFileExtension(BlobType type) {
    switch (type) {
    case BlobType::ShaderMeta: {
        return "meta";
    }
    case BlobType::ShaderBinary: {
        return "spv";
    }
    case BlobType::PipelineKey: {
        return "key";
    }
    case BlobType::ShaderProfile: {
        return "bin";
    }
    default:
        UNREACHABLE();
    }
}

void DataBase::Open() {
    if (opened) {
        return;
    }

    const auto& game_info = Common::ElfInfo::Instance();

    using namespace Common::FS;
    // The motion inputs' capture changes the shader profile, so they get a cache folder of
    // their own: switching a picture option on or off then doesn't throw away the other cache.
    const std::string cache_name =
        std::string{game_info.GameSerial()} +
        (Vulkan::HostPasses::Picture::MotionInputs() && Vulkan::HostPasses::FrameGen::Ready()
             ? "-motion"
             : "");
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        mz_zip_zero_struct(&zip_ar);

        cache_path = GetUserPath(PathType::CacheDir) /
                     std::filesystem::path{cache_name}.replace_extension(".zip");

        if (!mz_zip_reader_init_file(&zip_ar, cache_path.string().c_str(),
                                     MZ_ZIP_FLAG_READ_ALLOW_WRITING) ||
            !mz_zip_validate_archive(&zip_ar, 0)) {
            LOG_INFO(Render, "Cache archive {} is not found or archive is corrupted",
                     cache_path.string().c_str());
            mz_zip_reader_end(&zip_ar);
            mz_zip_writer_init_file(&zip_ar, cache_path.string().c_str(), 0);
        }
    } else {
        cache_path = GetUserPath(PathType::CacheDir) / cache_name;
        if (!std::filesystem::exists(cache_path)) {
            std::filesystem::create_directories(cache_path);
        }
    }

    io_worker = std::jthread{ProcessIO};
    opened = true;
}

void DataBase::Close() {
    if (!IsOpened()) {
        return;
    }

    io_worker.request_stop();
    io_worker.join();

    if (EmulatorSettings.IsPipelineCacheArchived()) {
        mz_zip_writer_finalize_archive(&zip_ar);
        mz_zip_writer_end(&zip_ar);
    }

    opened = false;
    LOG_INFO(Render, "Cache dumped");
}

void DataBase::Reset() {
    Close();
    std::error_code ec;
    std::filesystem::remove_all(cache_path, ec);
    if (ec) {
        LOG_WARNING(Render, "Failed to remove cache {}: {}", cache_path.string(), ec.message());
    }
    Open();
}

template <typename T>
bool WriteVector(const BlobType type, std::filesystem::path&& path_, std::vector<T>&& v) {
    {
        auto request = std::packaged_task<void()>{[=]() {
            auto path{path_};
            path.replace_extension(GetBlobFileExtension(type));
            if (EmulatorSettings.IsPipelineCacheArchived()) {
                ASSERT_MSG(!ar_is_read_only,
                           "The archive is read-only. Did you forget to call `FinishPreload`?");
                if (!mz_zip_writer_add_mem(&zip_ar, path.string().c_str(), v.data(),
                                           v.size() * sizeof(T), MZ_BEST_COMPRESSION)) {
                    LOG_ERROR(Render, "Failed to add {} to the archive", path.string().c_str());
                }
            } else {
                // Write beside the blob and rename it into place, so a crash mid-write never leaves
                // a truncated blob for the next warm-up to read.
                using namespace Common::FS;
                auto tmp_path = path;
                tmp_path += ".tmp";
                bool written{};
                {
                    const auto file = IOFile{tmp_path, FileAccessMode::Create};
                    written = file.IsOpen() && file.Write(v) == v.size();
                }
                std::error_code ec;
                // The returned count only says the data reached the stream's buffer: a write that
                // fails on flush (full disk) shows in the closed file's length.
                if (written) {
                    written = std::filesystem::file_size(tmp_path, ec) == v.size() * sizeof(T);
                }
                if (written) {
                    std::filesystem::rename(tmp_path, path, ec);
                    // A virus scanner or another program can hold either file without delete
                    // sharing for a moment.
                    for (int attempt = 0; ec && attempt < 3; ++attempt) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        std::filesystem::rename(tmp_path, path, ec);
                    }
                    if (ec) {
                        // Still held: write straight to the blob.
                        bool opened_blob{};
                        {
                            const auto file = IOFile{path, FileAccessMode::Create};
                            opened_blob = file.IsOpen();
                            written = opened_blob && file.Write(v) == v.size();
                        }
                        if (written) {
                            written = std::filesystem::file_size(path, ec) == v.size() * sizeof(T);
                        }
                        // Opening emptied the blob, so a short one is removed.
                        if (opened_blob && !written) {
                            std::filesystem::remove(path, ec);
                        }
                    }
                }
                if (!written) {
                    LOG_ERROR(Render, "Failed to write {}", path.string());
                }
                std::filesystem::remove(tmp_path, ec);
            }
        }};
        std::scoped_lock lock{m_request};
        req_queue.emplace(std::move(request));
    }

    std::scoped_lock lk{submit_mutex};
    ++num_requests;
    request_cv.notify_one();
    return true;
}

template <typename T>
void LoadVector(BlobType type, std::filesystem::path& path, std::vector<T>& v) {
    using namespace Common::FS;
    path.replace_extension(GetBlobFileExtension(type));
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        int index{-1};
        index = mz_zip_reader_locate_file(&zip_ar, path.string().c_str(), nullptr, 0);
        if (index < 0) {
            LOG_WARNING(Render, "File {} is not found in the archive", path.string().c_str());
            return;
        }
        mz_zip_archive_file_stat stat{};
        mz_zip_reader_file_stat(&zip_ar, index, &stat);
        v.resize(stat.m_uncomp_size / sizeof(T));
        mz_zip_reader_extract_to_mem(&zip_ar, index, v.data(), stat.m_uncomp_size, 0);
    } else {
        const auto file = IOFile{path, FileAccessMode::Read};
        v.resize(file.GetSize() / sizeof(T));
        file.Read(v);
    }
}

bool DataBase::Save(BlobType type, const std::string& name, std::vector<u8>&& data) {
    if (!opened) {
        return false;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return WriteVector(type, std::move(path), std::move(data));
}

bool DataBase::Save(BlobType type, const std::string& name, std::vector<u32>&& data) {
    if (!opened) {
        return false;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return WriteVector(type, std::move(path), std::move(data));
}

void DataBase::Load(BlobType type, const std::string& name, std::vector<u8>& data) {
    if (!opened) {
        return;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return LoadVector(type, path, data);
}

void DataBase::Load(BlobType type, const std::string& name, std::vector<u32>& data) {
    if (!opened) {
        return;
    }

    auto path = EmulatorSettings.IsPipelineCacheArchived() ? std::filesystem::path{name}
                                                           : cache_path / name;
    return LoadVector(type, path, data);
}

void DataBase::ForEachBlob(BlobType type, const std::function<void(std::vector<u8>&& data)>& func) {
    const auto& ext = GetBlobFileExtension(type);
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        const auto num_files = mz_zip_reader_get_num_files(&zip_ar);
        for (int index = 0; index < num_files; ++index) {
            std::array<char, MZ_ZIP_MAX_ARCHIVE_FILENAME_SIZE> file_name{};
            file_name.fill(0);
            mz_zip_reader_get_filename(&zip_ar, index, file_name.data(), file_name.size());
            if (std::string{file_name.data()}.ends_with(ext)) {
                mz_zip_archive_file_stat stat{};
                mz_zip_reader_file_stat(&zip_ar, index, &stat);
                std::vector<u8> data(stat.m_uncomp_size);
                mz_zip_reader_extract_to_mem(&zip_ar, index, data.data(), data.size(), 0);
                func(std::move(data));
            }
        }
    } else {
        for (const auto& file_name : std::filesystem::directory_iterator{cache_path}) {
            if (file_name.path().extension().string().ends_with(ext)) {
                using namespace Common::FS;
                const auto& file = IOFile{file_name, FileAccessMode::Read};
                if (file.IsOpen()) {
                    std::vector<u8> data(file.GetSize());
                    file.Read(data);
                    func(std::move(data));
                }
            }
        }
    }
}

void DataBase::Prefetch() {
    const char* setting = std::getenv("NHLPORT_CACHE_PREFETCH");
    if (!opened || EmulatorSettings.IsPipelineCacheArchived() ||
        (setting != nullptr && setting[0] == '0')) {
        return;
    }
    auto files = std::make_shared<std::vector<std::filesystem::path>>();
    std::error_code ec;
    for (std::filesystem::directory_iterator it{cache_path, ec}, end; !ec && it != end;
         it.increment(ec)) {
        files->push_back(it->path());
    }

    // The time goes into waiting for the disk and the virus scanner, not into the CPU.
    constexpr size_t NumThreads = 8;
    auto next = std::make_shared<std::atomic<size_t>>(0);
    for (size_t thread = 0; thread < NumThreads; ++thread) {
        prefetchers.emplace_back([files, next](std::stop_token stop) {
            std::vector<char> buffer(64 * 1024);
            while (!stop.stop_requested()) {
                const size_t index = next->fetch_add(1);
                if (index >= files->size()) {
                    break;
                }
                std::ifstream file{(*files)[index], std::ios::binary};
                while (file.read(buffer.data(), buffer.size())) {
                }
            }
        });
    }
}

void DataBase::FinishPreload() {
    prefetchers.clear(); // Asks them to stop and joins them.
    if (EmulatorSettings.IsPipelineCacheArchived()) {
        mz_zip_writer_init_from_reader(&zip_ar, cache_path.string().c_str());
        ar_is_read_only = false;
    }
}

} // namespace Storage
