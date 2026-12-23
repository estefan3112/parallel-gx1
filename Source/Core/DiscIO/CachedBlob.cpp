// Copyright 2025 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DiscIO/CachedBlob.h"

#include <cinttypes>
#include <cstring>

#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "Common/CommonTypes.h"
#include "Common/Logging/Log.h"
#include "Common/MemArena.h"
#include "Common/Thread.h"

#include "DiscIO/DiscScrubber.h"
#include "DiscIO/Volume.h"

namespace DiscIO
{
class CacheFiller final
{
public:
  // takes reader, which the thread frees when done with it
  explicit CacheFiller(BlobReader* reader, bool attempt_to_scrub)
      : m_thread_reader{reader}, m_attempt_to_scrub{attempt_to_scrub}
  {
    lazy_region_construct(&m_memory_region);
    m_thread =
        sthread_create([](void* self) { static_cast<CacheFiller*>(self)->ThreadFunc(); }, this);
  }

  ~CacheFiller()
  {
    retro_atomic_store_relaxed_int(&m_stop_thread, 1);
    common_join_thread(&m_thread);
    // the thread's reader, when the thread never ran
    DestroyBlobReader(m_thread_reader);
    lazy_region_destroy(&m_memory_region);
  }

  CacheFiller(const CacheFiller&) = delete;
  CacheFiller& operator=(const CacheFiller&) = delete;

  // A reference for another reader
  CacheFiller* AddRef()
  {
    retro_atomic_fetch_add_int(&m_refs, 1);
    return this;
  }
  // Drops a reference, freeing the filler with the last
  void Release()
  {
    if (retro_atomic_fetch_sub_int(&m_refs, 1) == 1)
      delete this;
  }

  bool Read(u64 offset, u64 size, u8* out_ptr)
  {
    if (size == 0)
    {
      // Just return early to safely handle a read of zero if that were to happen.
      // This avoids a m_memory_region_data initialization race.
      return true;
    }

    switch (GetCacheState(offset, size))
    {
    case CacheState::Cached:
      std::memcpy(out_ptr, m_memory_region_data + offset, size);
      return true;

    case CacheState::Scrubbed:
      WARN_LOG(DISCIO,
               "CachedBlobReader: Read(%" PRIu64 ", %" PRIu64
               ") hits a scrubbed cluster which is not cached.",
               offset, size);
      return false;

    default:
      return false;
    }
  }

private:
  enum class CacheState
  {
    Cached,
    NotCached,
    Scrubbed,
  };

  CacheState GetCacheState(u64 offset, u64 size)
  {
    const u64 cache_pos = static_cast<u64>(retro_atomic_load_acquire_64(&m_cache_filled_pos));

    const auto end_pos = offset + size;
    if (end_pos > cache_pos)
      return CacheState::NotCached;

    for (u64 i = offset; i < end_pos; i += DiscScrubber::CLUSTER_SIZE)
    {
      if (m_scrubber.CanBlockBeScrubbed(i))
        return CacheState::Scrubbed;
    }

    return CacheState::Cached;
  }

  void ThreadFunc()
  {
    BlobReader* const reader = m_thread_reader;
    m_thread_reader = nullptr;
    Fill(reader);
    DestroyBlobReader(reader);
  }

  void Fill(BlobReader* reader)
  {
    const bool attempt_to_scrub = m_attempt_to_scrub;
    static constexpr DT PERIODIC_LOG_TIME = DT_FROM_SECONDS(1);

    const auto start_time = core_clock_now();
    const u64 total_size = reader->GetDataSize();

    m_memory_region_data = static_cast<u8*>(lazy_region_create(&m_memory_region, total_size));
    if (m_memory_region_data == nullptr)
    {
      ERROR_LOG(DISCIO, "CachedBlobReader: Failed to create memory region.");
      return;
    }

    // Returns CLUSTER_SIZE or smaller at the end of the file.
    const auto get_read_size = [&](u64 pos) {
      const u64 left = total_size - pos;
      return left < u64(DiscScrubber::CLUSTER_SIZE) ? left : u64(DiscScrubber::CLUSTER_SIZE);
    };

    // Used for periodic progress logging.
    u64 total_bytes_to_commit = total_size;

    if (attempt_to_scrub)
    {
      Volume* const volume = CreateVolume(reader->CopyReader());
      const bool scrubbing = volume != nullptr && m_scrubber.SetupScrub(*volume);
      DestroyVolume(volume);
      if (scrubbing)
      {
        for (u64 i = 0; i < total_size; i += DiscScrubber::CLUSTER_SIZE)
        {
          if (m_scrubber.CanBlockBeScrubbed(i))
            total_bytes_to_commit -= get_read_size(i);
        }
      }
      else
      {
        WARN_LOG(DISCIO, "CachedBlobReader: Failed to scrub. The entire file will be cached.");
      }
    }

    auto next_log_time = start_time + PERIODIC_LOG_TIME;
    u64 read_offset = 0;
    u64 committed_count = 0;

    while (true)
    {
      if (retro_atomic_load_relaxed_int(&m_stop_thread))
      {
        INFO_LOG(DISCIO, "CachedBlobReader: Stopped");
        break;
      }

      const auto read_size = get_read_size(read_offset);
      if (read_size == 0)
      {
        const double total_time = DT_TO_SECONDS(core_clock_now() - start_time);

        static constexpr auto mib_scale = double(1 << 20);

        NOTICE_LOG(DISCIO, "CachedBlobReader: Completed. Cached %.2f of %.2f MiB in %.2f seconds.",
                   committed_count / mib_scale, total_size / mib_scale, total_time);
        break;
      }

      if (!m_scrubber.CanBlockBeScrubbed(read_offset))
      {
        lazy_region_ensure_pages_writable(&m_memory_region, read_offset, read_size);

        if (!reader->Read(read_offset, read_size, m_memory_region_data + read_offset))
        {
          ERROR_LOG(DISCIO, "CachedBlobReader: Read(%" PRIu64 ", %" PRIu64 ") failed.", read_offset,
                    read_size);
          break;
        }

        committed_count += read_size;
      }

      read_offset += read_size;
      retro_atomic_store_release_64(&m_cache_filled_pos, static_cast<s64>(read_offset));

      if (const auto now = core_clock_now(); now >= next_log_time)
      {
        INFO_LOG(DISCIO, "CachedBlobReader: Progress: %" PRIu64 "%%",
                 committed_count * 100 / total_bytes_to_commit);
        next_log_time = now + PERIODIC_LOG_TIME;
      }
    }
  }

  // The thread has read non-scrubbed bytes into memory up to this point.
  retro_atomic_64_t m_cache_filled_pos{};

  lazy_region_t m_memory_region;
  u8* m_memory_region_data{};

  DiscScrubber m_scrubber;

  retro_atomic_int_t m_refs{1};
  retro_atomic_int_t m_stop_thread{};
  BlobReader* m_thread_reader;  // handed to the thread, which frees it
  bool m_attempt_to_scrub;
  sthread_t* m_thread = nullptr;
};

CachedBlobReader::CachedBlobReader(BlobReader* reader, bool attempt_to_scrub)
    : m_cache_filler{new CacheFiller(reader->CopyReader(), attempt_to_scrub)}, m_reader{reader}
{
  INFO_LOG(DISCIO, "CachedBlobReader: Created");
}

CachedBlobReader::CachedBlobReader(CacheFiller* cache_filler, BlobReader* reader)
    : m_cache_filler{cache_filler}, m_reader{reader}
{
  INFO_LOG(DISCIO, "CachedBlobReader: Copied");
}

CachedBlobReader::~CachedBlobReader()
{
  DestroyBlobReader(m_reader);
  m_cache_filler->Release();
}

BlobReader* CachedBlobReader::CopyReader() const
{
  return new CachedBlobReader(m_cache_filler->AddRef(), m_reader->CopyReader());
}

BlobType CachedBlobReader::GetBlobType() const
{
  return m_reader->GetBlobType();
}

u64 CachedBlobReader::GetRawSize() const
{
  return GetDataSize();
}

u64 CachedBlobReader::GetDataSize() const
{
  return m_reader->GetDataSize();
}

DataSizeType CachedBlobReader::GetDataSizeType() const
{
  return m_reader->GetDataSizeType();
}

bool CachedBlobReader::Read(u64 offset, u64 size, u8* out_ptr)
{
  return m_cache_filler->Read(offset, size, out_ptr) || m_reader->Read(offset, size, out_ptr);
}

BlobReader* CreateCachedBlobReader(BlobReader* reader)
{
  if (reader->IsCached())  // This is already CachedBlobReader.
    return reader;

  return new CachedBlobReader(reader, false);
}

BlobReader* CreateScrubbingCachedBlobReader(BlobReader* reader)
{
  if (reader->IsCached())  // This reader is already a CachedBlobReader.
    return reader;

  return new CachedBlobReader(reader, true);
}

}  // namespace DiscIO
