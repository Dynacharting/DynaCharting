// ENC-1710 — a CpuBufferStore that reports what the last writes TOUCHED, the
// instrument dc_enc1710_incremental_append and dc_enc1710_append_bench measure
// O(Δ) with. It reads the store's own pending upload state (the dirty ranges
// uploadDirty() would push, or the whole buffer when a full upload is pending),
// so "touched" means exactly the bytes a GPU upload would carry.
#pragma once

#include "dc/render/CpuBufferStore.hpp"

#include <cstdint>

namespace enc1710 {

class ProbeStore : public dc::CpuBufferStore {
 public:
  // Bytes of `id` that are pending upload since the last settle().
  std::uint64_t touched(dc::Id id) const {
    auto it = entries_.find(id);
    if (it == entries_.end()) return 0;
    if (it->second.needsFullUpload) return it->second.cpuData.size();
    std::uint64_t n = 0;
    for (const auto& r : it->second.dirty) n += r.length;
    return n;
  }
  // Lowest dirty offset of `id` (UINT32_MAX when nothing is dirty, 0 when a
  // full upload is pending).
  std::uint32_t firstDirty(dc::Id id) const {
    auto it = entries_.find(id);
    if (it == entries_.end()) return UINT32_MAX;
    if (it->second.needsFullUpload) return 0;
    return it->second.dirty.empty() ? UINT32_MAX : it->second.dirty.front().offset;
  }
  // Bytes the NEXT uploadDirty() would push for `id` to a device that already
  // holds it: the whole buffer when it has outgrown the device capacity
  // (CpuBufferStore::needsFull — capacity is set to the exact size on every full
  // upload, LIMITATIONS.md DC-L-1710), otherwise the dirty ranges.
  std::uint64_t deviceUpload(dc::Id id) const {
    auto it = entries_.find(id);
    if (it == entries_.end()) return 0;
    if (needsFull(it->second, /*hasDeviceBuffer=*/true)) return it->second.cpuData.size();
    return touched(id);
  }
  bool fullPending(dc::Id id) const {
    auto it = entries_.find(id);
    return it != entries_.end() && it->second.needsFullUpload;
  }
  // Pretend every pending upload happened (what uploadDirty() does to the CPU
  // bookkeeping), so the next measurement starts from zero.
  void settle() {
    for (auto& [id, e] : entries_) {
      e.dirty.clear();
      e.needsFullUpload = false;
      e.gpuCapacity = static_cast<std::uint32_t>(e.cpuData.size());
    }
  }
};

}  // namespace enc1710
