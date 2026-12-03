// Copyright (c) 2013 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROMIUMOS_WIDE_PROFILING_ADDRESS_MAPPER_H_
#define CHROMIUMOS_WIDE_PROFILING_ADDRESS_MAPPER_H_

#include <stddef.h>
#include <stdint.h>

#include <map>
#include <set>

#include "compat/check.h"

namespace quipper {

class AddressMapper {
 public:
  // The "alignment" argument sets the page alignment size.
  // It must be either zero or a power of 2.
  explicit AddressMapper(uint64_t alignment = 0) : page_alignment_(alignment) {
    CHECK(alignment == 0 || (alignment & (alignment - 1)) == 0)
        << "Alignment must be 0 or a power of 2.";
    free_gaps_by_addr_.emplace(0, UINT64_MAX);
    free_gaps_by_size_.insert(FreeGapSizeKey{UINT64_MAX, 0});
  }

  AddressMapper(const AddressMapper&) = default;
  AddressMapper& operator=(const AddressMapper&) = default;

  // Maps a new address range [real_addr, real_addr + length) to quipper space.
  //
  // |id| is an identifier value to be stored along with the mapping.
  // AddressMapper does not care whether it is unique compared to all other IDs
  // passed in. That is up to the caller to keep track of.
  //
  // |offset_base| represents the offset within the original region at which the
  // mapping begins. The original region can be much larger than the mapped
  // region.
  // e.g. Given a mapped region with real_addr=0x4000 and size=0x2000
  // mapped with offset_base=0x10000, then the address 0x5000 maps to an offset
  // of 0x11000 = (0x5000 - 0x4000 + 0x10000).
  //
  // If |allow_unaligned_mappings| is true, it is acceptable for "real_addr"
  // to not be aligned to the alignment set in the constructor. If it is false,
  // and "real_addr" is not aligned, the mapping will fail.
  //
  // Returns true if the mapping was successful, and false otherwise.
  bool MapWithID(uint64_t real_addr, uint64_t size, uint64_t id,
                 uint64_t offset_base, bool allow_unaligned_mappings) {
    return MapWithIDInternal(real_addr, size, id, offset_base, true,
                             allow_unaligned_mappings);
  }

  // Looks up |real_addr| and returns the mapped address.
  bool GetMappedAddress(uint64_t real_addr, uint64_t* mapped_addr) const;

  // Looks up |real_addr| and returns the mapped address, the mapping's ID, and
  // the offset from the start of the mapped space.
  bool GetMappedAddressIDAndOffset(uint64_t real_addr, uint64_t* mapped_addr,
                                   uint64_t* id, uint64_t* offset) const;

  // Dumps the state of the address mapper to logs. Useful for debugging.
  void DumpToLog() const;

 private:
  struct MappedRange {
    uint64_t real_addr;
    uint64_t mapped_addr;
    uint64_t size;

    uint64_t id;
    uint64_t offset_base;

    // Determines if this range intersects another range in real space.
    inline bool Intersects(const MappedRange& range) const {
      return (real_addr <= range.real_addr + range.size - 1) &&
             (real_addr + size - 1 >= range.real_addr);
    }

    // Determines if this range fully covers another range in real space.
    inline bool Covers(const MappedRange& range) const {
      return (real_addr <= range.real_addr) &&
             (real_addr + size - 1 >= range.real_addr + range.size - 1);
    }

    // Determines if this range contains the given address |addr|.
    inline bool ContainsAddress(uint64_t addr) const {
      return (addr >= real_addr && addr <= real_addr + size - 1);
    }
  };

  // Secondary index key for |free_gaps_by_size_|, pairing a gap's usable
  // (page-aligned) length with its starting address in |free_gaps_by_addr_|.
  //
  // Storing both the lookup input (usable_size) and lookup output (gap_start)
  // in a single ordered set avoids a map-of-sets: best-fit allocation calls
  // free_gaps_by_size_.lower_bound(FreeGapSizeKey{required_size, 0}). Because
  // Less orders lexicographically by (usable_size, gap_start) and gap_start is
  // unsigned (>= 0), this finds the smallest usable_size >= required_size,
  // breaking ties by lowest gap_start; the returned entry's gap_start then
  // identifies the gap to allocate from in |free_gaps_by_addr_|.
  struct FreeGapSizeKey {
    uint64_t usable_size;
    uint64_t gap_start;

    struct Less {
      bool operator()(const FreeGapSizeKey& a, const FreeGapSizeKey& b) const {
        return a.usable_size != b.usable_size ? a.usable_size < b.usable_size
                                              : a.gap_start < b.gap_start;
      }
    };
  };

  using MappingMap = std::map<uint64_t, MappedRange>;
  using FreeGapByAddrMap = std::map<uint64_t, uint64_t>;
  using FreeGapBySizeSet = std::set<FreeGapSizeKey, FreeGapSizeKey::Less>;

  friend class AddressMapperTestPeer;

  bool MapWithIDInternal(uint64_t real_addr, uint64_t size, uint64_t id,
                         uint64_t offset_base, bool remove_existing_mappings,
                         bool allow_unaligned_mappings);

  // Splits |old_range_iter| around |range| and maps the resulting pieces.
  bool SplitAndMap(MappingMap::iterator old_range_iter,
                   const MappedRange& range, bool allow_unaligned_mappings);

  // Allocates a free block in quipper space using best-fit and inserts |range|
  // into |real_addr_to_mapped_range_|.
  bool AllocateAndInsertRange(MappedRange range);

  // Returns true if there are no mappings.
  bool IsEmpty() const { return real_addr_to_mapped_range_.empty(); }

  // Returns an iterator to a MappedRange in |real_addr_to_mapped_range_| that
  // contains |real_addr|. Returns |real_addr_to_mapped_range_.end()| if no
  // range contains |real_addr|.
  MappingMap::const_iterator GetRangeContainingAddress(
      uint64_t real_addr) const;

  // Removes an existing address mapping, releasing its quipper space, and
  // returns an iterator to the next element in |real_addr_to_mapped_range_|.
  MappingMap::iterator Unmap(MappingMap::iterator mapping_iter);

  // Returns the usable length of a free gap [gap_start, gap_end), i.e., the
  // bytes from the first page-aligned address >= gap_start to gap_end.
  uint64_t GetUsableSize(uint64_t gap_start, uint64_t gap_end) const;

  // Inserts a free gap [gap_start, gap_end) that is not adjacent to any
  // existing free gap. Empty intervals (gap_start >= gap_end) are ignored.
  void AddFreeGap(uint64_t gap_start, uint64_t gap_end);

  // Removes |gap_iter| from both |free_gaps_by_addr_| and |free_gaps_by_size_|
  // and returns an iterator to the next element in |free_gaps_by_addr_|.
  FreeGapByAddrMap::iterator EraseFreeGap(FreeGapByAddrMap::iterator gap_iter);

  // Releases [start, start + size) back to the free-gap maps, coalescing with
  // adjacent free gaps if present.
  void ReleaseFreeSpace(uint64_t start, uint64_t size);

  // Given an address, and a nonzero, power-of-two |page_alignment_| value,
  // returns the offset of the address from the start of the page it is on.
  // Equivalent to |addr % page_alignment_|. Should not be called if
  // |page_alignment_| is zero.
  uint64_t GetAlignedOffset(uint64_t addr) const {
    return addr & (page_alignment_ - 1);
  }

  // Maps real starting addresses to their MappedRange entries.
  MappingMap real_addr_to_mapped_range_;

  // Maximal (coalesced) unmapped intervals [gap_start, gap_end) in quipper
  // space [0, UINT64_MAX), keyed by gap_start.
  FreeGapByAddrMap free_gaps_by_addr_;

  // Secondary index over |free_gaps_by_addr_| storing (usable_size, gap_start)
  // for every free gap with usable_size > 0, enabling O(log N) best-fit lookup.
  FreeGapBySizeSet free_gaps_by_size_;

  // If set to nonzero, use this as a mapping page boundary. If a mapping does
  // not begin at a multiple of this value, the remapped address should be given
  // an offset that is the remainder.
  //
  // e.g. if alignment=0x1000 and a mapping starts at 0x520100, then the
  // remapping should treat the mapping as starting at 0x520000, but addresses
  // are only valid starting at 0x520100.
  uint64_t page_alignment_;
};

}  // namespace quipper

#endif  // CHROMIUMOS_WIDE_PROFILING_ADDRESS_MAPPER_H_
