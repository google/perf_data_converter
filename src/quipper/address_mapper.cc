// Copyright (c) 2013 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "address_mapper.h"

#include <cstdint>
#include <ios>
#include <iterator>

#include "base/logging.h"

namespace quipper {

bool AddressMapper::MapWithIDInternal(uint64_t real_addr, uint64_t size,
                                      uint64_t id, uint64_t offset_base,
                                      bool remove_existing_mappings,
                                      bool allow_unaligned_mappings) {
  if (size == 0) {
    LOG(ERROR) << "Must allocate a nonzero-length address range.";
    return false;
  }

  if (allow_unaligned_mappings && !remove_existing_mappings) {
    LOG(ERROR)
        << "Unaligned mappings have to be able to overwite existing mappings.";
    return false;
  }

  // Check that this mapping does not overflow the address space.
  if (real_addr + size - 1 != UINT64_MAX && !(real_addr + size > real_addr)) {
    DumpToLog();
    LOG(ERROR) << "Address mapping at " << std::hex << real_addr
               << " with size " << std::hex << size << " overflows.";
    return false;
  }

  // Check that the mapping can fit in half-open quipper space [0, UINT64_MAX)
  // once page alignment padding is added, before unmapping overlapping ranges.
  // The real-space check above allows real_addr + size == 2^64 (ending at
  // UINT64_MAX), so when 0 < real_addr < page_alignment_ (where page_offset ==
  // real_addr), size + page_offset would overflow uint64_t to 0.
  const uint64_t page_offset =
      page_alignment_ != 0 ? GetAlignedOffset(real_addr) : 0;
  if (size > UINT64_MAX - page_offset) {
    DumpToLog();
    LOG(ERROR) << "Could not find space to map addr=" << std::hex << real_addr
               << " with size " << std::hex << size;
    return false;
  }

  MappedRange range;
  range.real_addr = real_addr;
  range.mapped_addr = 0;
  range.size = size;
  range.id = id;
  range.offset_base = offset_base;

  // Check for collision with existing mappings in real space.
  // lower_bound returns the first range with starting addr >= |real_addr|. The
  // preceding range could also overlap with the new range.
  const uint64_t range_end = real_addr + size - 1;
  auto map_iter = real_addr_to_mapped_range_.lower_bound(real_addr);
  if (map_iter != real_addr_to_mapped_range_.begin()) --map_iter;

  while (map_iter != real_addr_to_mapped_range_.end() &&
         map_iter->first <= range_end) {
    const MappedRange& existing = map_iter->second;
    if (!existing.Intersects(range)) {
      ++map_iter;
      continue;
    }
    // Quit if existing ranges that collide aren't supposed to be removed.
    if (!remove_existing_mappings) return false;
    // If an existing range strictly covers the new range, split or shrink it to
    // make room. Because existing ranges are pairwise disjoint, no other range
    // can intersect |range|.
    if (existing.Covers(range) && existing.size > range.size) {
      return SplitAndMap(map_iter, range, allow_unaligned_mappings);
    }
    map_iter = Unmap(map_iter);
  }

  return AllocateAndInsertRange(range);
}

bool AddressMapper::SplitAndMap(MappingMap::iterator old_range_iter,
                                const MappedRange& range,
                                bool allow_unaligned_mappings) {
  const MappedRange old_range = old_range_iter->second;
  const uint64_t gap_before = range.real_addr - old_range.real_addr;
  const uint64_t gap_after = old_range.size - gap_before - range.size;

  // If the new mapping is not aligned to a page boundary at either split point,
  // splitting requires moving the surviving portions to new page boundaries,
  // which is only allowed when |allow_unaligned_mappings| is true (e.g. fake
  // JIT events for dynamically generated code).
  const bool is_aligned_split =
      page_alignment_ == 0 ||
      ((gap_before == 0 || GetAlignedOffset(range.real_addr) == 0) &&
       (gap_after == 0 || GetAlignedOffset(range.real_addr + range.size) == 0));

  if (!is_aligned_split && !allow_unaligned_mappings) {
    LOG(ERROR) << "Split mapping must result in page-aligned mappings.";
    return false;
  }

  MappedRange head = old_range;
  head.size = gap_before;

  MappedRange tail = old_range;
  if (gap_after > 0) {
    tail.real_addr = range.real_addr + range.size;
    tail.mapped_addr = old_range.mapped_addr + gap_before + range.size;
    tail.size = gap_after;
    tail.offset_base = old_range.offset_base + gap_before + range.size;
  }

  // When the split boundaries are page-aligned (or page_alignment_ == 0), the
  // resulting pieces fit in place inside |old_range|'s existing quipper space.
  if (is_aligned_split) {
    real_addr_to_mapped_range_.erase(old_range_iter);
    if (gap_before > 0) {
      real_addr_to_mapped_range_.emplace(head.real_addr, head);
    }
    MappedRange middle = range;
    middle.mapped_addr = old_range.mapped_addr + gap_before;
    real_addr_to_mapped_range_.emplace(middle.real_addr, middle);
    if (gap_after > 0) {
      real_addr_to_mapped_range_.emplace(tail.real_addr, tail);
    }
    return true;
  }

  // Misaligned split with |allow_unaligned_mappings|: release |old_range| and
  // allocate fresh page-aligned quipper space for each piece.
  Unmap(old_range_iter);

  if (gap_before > 0 && !AllocateAndInsertRange(head)) {
    LOG(ERROR) << "Could not map old range from " << std::hex << head.real_addr
               << " to " << head.real_addr + head.size;
    return false;
  }
  if (!AllocateAndInsertRange(range)) {
    LOG(ERROR) << "Could not map new range at " << std::hex << range.real_addr
               << " to " << range.real_addr + range.size << " over old range";
    return false;
  }
  if (gap_after > 0 && !AllocateAndInsertRange(tail)) {
    LOG(ERROR) << "Could not map old range from " << std::hex << tail.real_addr
               << " to " << tail.real_addr + tail.size;
    return false;
  }

  return true;
}

bool AddressMapper::AllocateAndInsertRange(MappedRange range) {
  const uint64_t page_offset =
      page_alignment_ != 0 ? GetAlignedOffset(range.real_addr) : 0;
  if (range.size > UINT64_MAX - page_offset) {
    DumpToLog();
    LOG(ERROR) << "Could not find space to map addr=" << std::hex
               << range.real_addr << " with size " << std::hex << range.size;
    return false;
  }
  const uint64_t required_size = range.size + page_offset;

  // Find the smallest free gap whose usable (aligned) length fits the range.
  auto size_iter =
      free_gaps_by_size_.lower_bound(FreeGapSizeKey{required_size, 0});
  if (size_iter == free_gaps_by_size_.end()) {
    DumpToLog();
    LOG(ERROR) << "Could not find space to map addr=" << std::hex
               << range.real_addr << " with size " << std::hex << range.size;
    return false;
  }

  const uint64_t usable_size = size_iter->usable_size;
  const uint64_t gap_start = size_iter->gap_start;
  auto addr_iter = free_gaps_by_addr_.find(gap_start);
  if (addr_iter == free_gaps_by_addr_.end()) {
    LOG(ERROR) << "Missing free gap starting at 0x" << std::hex << gap_start;
    return false;
  }
  const uint64_t gap_end = addr_iter->second;
  if (gap_end < gap_start || gap_end - gap_start < usable_size) {
    LOG(ERROR) << "Inconsistent free gap [0x" << std::hex << gap_start << ", 0x"
               << gap_end << ") for usable size 0x" << usable_size;
    return false;
  }
  free_gaps_by_size_.erase(size_iter);
  free_gaps_by_addr_.erase(addr_iter);

  const uint64_t aligned_start = gap_end - usable_size;
  range.mapped_addr = aligned_start + page_offset;
  const uint64_t mapped_end = range.mapped_addr + range.size;

  // Re-insert any remaining unmapped slivers before and after the new mapping.
  AddFreeGap(gap_start, range.mapped_addr);
  AddFreeGap(mapped_end, gap_end);

  real_addr_to_mapped_range_.emplace(range.real_addr, range);
  return true;
}

void AddressMapper::DumpToLog() const {
  for (const auto& entry : real_addr_to_mapped_range_) {
    const MappedRange& range = entry.second;
    LOG(INFO) << " real_addr: 0x" << std::hex << range.real_addr
              << " mapped: 0x" << std::hex << range.mapped_addr << " base: 0x"
              << std::hex << range.mapped_addr << " id: 0x" << std::hex
              << range.id << " size: 0x" << std::hex << range.size;
  }
}

// Looks up |real_addr| and returns the mapped address.
bool AddressMapper::GetMappedAddress(uint64_t real_addr,
                                     uint64_t* mapped_addr) const {
  MappingMap::const_iterator iter = GetRangeContainingAddress(real_addr);
  if (iter == real_addr_to_mapped_range_.end()) return false;

  *mapped_addr = iter->second.mapped_addr + real_addr - iter->second.real_addr;
  return true;
}

// Looks up |real_addr| and returns the mapping's ID and offset from the
// start of the mapped space.
bool AddressMapper::GetMappedAddressIDAndOffset(uint64_t real_addr,
                                                uint64_t* mapped_addr,
                                                uint64_t* id,
                                                uint64_t* offset) const {
  MappingMap::const_iterator iter = GetRangeContainingAddress(real_addr);
  if (iter == real_addr_to_mapped_range_.end()) return false;

  const MappedRange& range = iter->second;
  *mapped_addr = real_addr - range.real_addr + range.mapped_addr;
  *id = range.id;
  *offset = real_addr - range.real_addr + range.offset_base;
  return true;
}

AddressMapper::MappingMap::iterator AddressMapper::Unmap(
    MappingMap::iterator mapping_iter) {
  const uint64_t mapped_addr = mapping_iter->second.mapped_addr;
  const uint64_t size = mapping_iter->second.size;
  MappingMap::iterator next_iter =
      real_addr_to_mapped_range_.erase(mapping_iter);
  ReleaseFreeSpace(mapped_addr, size);
  return next_iter;
}

uint64_t AddressMapper::GetUsableSize(uint64_t gap_start,
                                      uint64_t gap_end) const {
  if (gap_start >= gap_end) return 0;
  const uint64_t gap_size = gap_end - gap_start;
  if (page_alignment_ == 0) return gap_size;
  const uint64_t page_offset = GetAlignedOffset(gap_start);
  if (page_offset == 0) return gap_size;
  const uint64_t alignment_padding = page_alignment_ - page_offset;
  if (gap_size <= alignment_padding) return 0;
  return gap_size - alignment_padding;
}

void AddressMapper::AddFreeGap(uint64_t gap_start, uint64_t gap_end) {
  if (gap_start >= gap_end) return;
  free_gaps_by_addr_.emplace(gap_start, gap_end);
  const uint64_t usable_size = GetUsableSize(gap_start, gap_end);
  if (usable_size > 0) {
    free_gaps_by_size_.insert(FreeGapSizeKey{usable_size, gap_start});
  }
}

AddressMapper::FreeGapByAddrMap::iterator AddressMapper::EraseFreeGap(
    FreeGapByAddrMap::iterator gap_iter) {
  const uint64_t usable_size = GetUsableSize(gap_iter->first, gap_iter->second);
  if (usable_size > 0) {
    free_gaps_by_size_.erase(FreeGapSizeKey{usable_size, gap_iter->first});
  }
  return free_gaps_by_addr_.erase(gap_iter);
}

void AddressMapper::ReleaseFreeSpace(uint64_t start, uint64_t size) {
  uint64_t new_start = start;
  uint64_t new_end = start + size;

  auto next = free_gaps_by_addr_.lower_bound(start);
  if (next != free_gaps_by_addr_.begin()) {
    auto prev = std::prev(next);
    if (prev->second == start) {
      new_start = prev->first;
      next = EraseFreeGap(prev);
    }
  }
  if (next != free_gaps_by_addr_.end() && next->first == new_end) {
    new_end = next->second;
    EraseFreeGap(next);
  }
  AddFreeGap(new_start, new_end);
}

AddressMapper::MappingMap::const_iterator
AddressMapper::GetRangeContainingAddress(uint64_t real_addr) const {
  // Find the first range that has a higher real address than the given one.
  MappingMap::const_iterator target_map_iter =
      real_addr_to_mapped_range_.upper_bound(real_addr);

  if (target_map_iter == real_addr_to_mapped_range_.begin()) {
    // The lowest real address in existing mappings is higher than the new
    // mapping address, so |real_addr| does not fall into any mapping.
    return real_addr_to_mapped_range_.end();
  }

  // Otherwise, the previous mapping could possibly contain |real_addr|.
  --target_map_iter;
  if (!target_map_iter->second.ContainsAddress(real_addr)) {
    return real_addr_to_mapped_range_.end();
  }

  return target_map_iter;
}

}  // namespace quipper
