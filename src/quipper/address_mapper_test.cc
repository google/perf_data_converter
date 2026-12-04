// Copyright (c) 2013 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "address_mapper.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ios>
#include <memory>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "compat/test.h"
#include "test_utils.h"

namespace quipper {

namespace {

struct Range {
  uint64_t addr;
  uint64_t size;
  uint64_t id;
  uint64_t base_offset;

  Range() : addr(0), size(0), id(0), base_offset(0) {}

  Range(uint64_t addr, uint64_t size, uint64_t id, uint64_t base_offset)
      : addr(addr), size(size), id(id), base_offset(base_offset) {}

  bool contains(const uint64_t check_addr) const {
    return (check_addr >= addr && check_addr < addr + size);
  }
};

// Some address ranges to map.  It is important that none of these overlap with
// each other, nor are any two of them contiguous.
const Range kMapRanges[] = {
    Range(0xff000000, 0x100000, 0xdeadbeef, 0),
    Range(0x00a00000, 0x10000, 0xcafebabe, 0),
    Range(0x0c000000, 0x1000000, 0x900df00d, 0),
    Range(0x00001000, 0x30000, 0x9000091e, 0),
};

// List of real addresses that are not in the above ranges.
const uint64_t kAddressesNotInRanges[] = {
    0x00000000, 0x00000100, 0x00038000, 0x00088888, 0x00100000, 0x004fffff,
    0x00a20000, 0x00cc0000, 0x00ffffff, 0x03e00000, 0x0b000000, 0x0d100000,
    0x0fffffff, 0x1fffffff, 0x7ffffff0, 0xdffffff0, 0xfe000000, 0xffffffff,
};

// Number of regularly-spaced intervals within a mapped range to test.
const int kNumRangeTestIntervals = 8;

// A simple test function to convert a real address to a mapped address.
// Address ranges in |ranges| are mapped starting at address 0.
uint64_t GetMappedAddressFromRanges(const Range* ranges,
                                    const unsigned int num_ranges,
                                    const uint64_t addr) {
  unsigned int i;
  uint64_t mapped_range_addr;
  for (i = 0, mapped_range_addr = 0; i < num_ranges;
       mapped_range_addr += ranges[i].size, ++i) {
    const Range& range = ranges[i];
    if (range.contains(addr)) return (addr - range.addr) + mapped_range_addr;
  }
  return static_cast<uint64_t>(-1);
}

}  // namespace

// A helper class that can access private members of AddressMapper for testing.
class AddressMapperTestPeer {
 public:
  // Returns the number of address ranges that are currently mapped.
  static size_t GetNumMappedRanges(const AddressMapper& mapper) {
    return mapper.real_addr_to_mapped_range_.size();
  }

  // Returns the maximum length of quipper space containing mapped areas.
  // There may be gaps in between blocks.
  // If the result is 2^64 (all of quipper space), this returns 0.
  static uint64_t GetMaxMappedLength(const AddressMapper& mapper) {
    if (mapper.IsEmpty()) return 0;

    uint64_t min = 0;
    if (!mapper.free_gaps_by_addr_.empty() &&
        mapper.free_gaps_by_addr_.begin()->first == 0) {
      min = mapper.free_gaps_by_addr_.begin()->second;
    }

    uint64_t max = UINT64_MAX;
    if (!mapper.free_gaps_by_addr_.empty() &&
        mapper.free_gaps_by_addr_.rbegin()->second == UINT64_MAX) {
      max = mapper.free_gaps_by_addr_.rbegin()->first;
    }

    return max - min;
  }

  // Verifies all internal invariants of |mapper|:
  // - Real-space ranges are non-empty, non-overflowing, and pairwise disjoint.
  // - Mapped ranges and free gaps partition [0, UINT64_MAX) with no overlaps.
  // - Free gaps in |free_gaps_by_addr_| are non-empty and maximally coalesced.
  // - |free_gaps_by_size_| matches all positive-usable-size free gaps 1:1.
  // - Every mapped range preserves page alignment when |page_alignment_| != 0.
  static testing::AssertionResult VerifyInvariants(
      const AddressMapper& mapper) {
    std::vector<std::pair<uint64_t, uint64_t>> intervals;
    intervals.reserve(mapper.real_addr_to_mapped_range_.size() +
                      mapper.free_gaps_by_addr_.size());

    uint64_t prev_real_end = 0;
    bool has_prev_real = false;
    for (const auto& entry : mapper.real_addr_to_mapped_range_) {
      const auto& range = entry.second;
      if (entry.first != range.real_addr) {
        return testing::AssertionFailure()
               << "Map key 0x" << std::hex << entry.first
               << " != range.real_addr 0x" << range.real_addr;
      }
      if (range.size == 0) {
        return testing::AssertionFailure() << "Zero-size range at real_addr 0x"
                                           << std::hex << range.real_addr;
      }
      const uint64_t real_end = range.real_addr + range.size - 1;
      if (real_end < range.real_addr) {
        return testing::AssertionFailure()
               << "Real-space overflow for range at 0x" << std::hex
               << range.real_addr << " size 0x" << range.size;
      }
      if (has_prev_real && prev_real_end >= range.real_addr) {
        return testing::AssertionFailure()
               << "Overlapping real-space ranges: prev_end 0x" << std::hex
               << prev_real_end << " >= next start 0x" << range.real_addr;
      }
      prev_real_end = real_end;
      has_prev_real = true;

      if (range.size > UINT64_MAX - range.mapped_addr) {
        return testing::AssertionFailure()
               << "Quipper-space overflow for mapped_addr 0x" << std::hex
               << range.mapped_addr << " size 0x" << range.size;
      }
      if (mapper.page_alignment_ != 0 &&
          mapper.GetAlignedOffset(range.real_addr) !=
              mapper.GetAlignedOffset(range.mapped_addr)) {
        return testing::AssertionFailure()
               << "Alignment mismatch: real_addr 0x" << std::hex
               << range.real_addr << " mapped_addr 0x" << range.mapped_addr;
      }
      intervals.emplace_back(range.mapped_addr, range.mapped_addr + range.size);
    }

    uint64_t prev_free_end = 0;
    bool has_prev_free = false;
    size_t expected_size_entries = 0;
    for (const auto& gap : mapper.free_gaps_by_addr_) {
      if (gap.first >= gap.second) {
        return testing::AssertionFailure()
               << "Empty/inverted free gap [0x" << std::hex << gap.first
               << ", 0x" << gap.second << ")";
      }
      if (has_prev_free && prev_free_end >= gap.first) {
        return testing::AssertionFailure()
               << "Uncoalesced or overlapping free gaps: prev_end 0x"
               << std::hex << prev_free_end << ", next start 0x" << gap.first;
      }
      prev_free_end = gap.second;
      has_prev_free = true;

      const uint64_t usable = mapper.GetUsableSize(gap.first, gap.second);
      if (usable > 0) {
        ++expected_size_entries;
        if (mapper.free_gaps_by_size_.count(
                AddressMapper::FreeGapSizeKey{usable, gap.first}) != 1U) {
          return testing::AssertionFailure()
                 << "Missing free_gaps_by_size_ entry for usable=0x" << std::hex
                 << usable << " gap_start=0x" << gap.first;
        }
      }
      intervals.emplace_back(gap.first, gap.second);
    }
    if (expected_size_entries != mapper.free_gaps_by_size_.size()) {
      return testing::AssertionFailure()
             << "free_gaps_by_size_ size mismatch: expected "
             << expected_size_entries << ", got "
             << mapper.free_gaps_by_size_.size();
    }

    std::sort(intervals.begin(), intervals.end());
    uint64_t cursor = 0;
    for (const auto& interval : intervals) {
      if (cursor != interval.first) {
        return testing::AssertionFailure()
               << "Quipper-space partition mismatch: expected 0x" << std::hex
               << cursor << ", got 0x" << interval.first;
      }
      cursor = interval.second;
    }
    if (cursor != UINT64_MAX) {
      return testing::AssertionFailure()
             << "Quipper-space partition ended at 0x" << std::hex << cursor
             << " instead of UINT64_MAX";
    }
    return testing::AssertionSuccess();
  }

  static bool MapWithIDInternal(AddressMapper& mapper, uint64_t real_addr,
                                uint64_t size, uint64_t id,
                                uint64_t offset_base,
                                bool remove_existing_mappings,
                                bool allow_unaligned_mappings) {
    return mapper.MapWithIDInternal(real_addr, size, id, offset_base,
                                    remove_existing_mappings,
                                    allow_unaligned_mappings);
  }
};

// The unit test class for AddressMapper.
class AddressMapperTest : public ::testing::Test {
 public:
  AddressMapperTest() {}
  ~AddressMapperTest() {}

  virtual void SetUp() { mapper_.reset(new AddressMapper); }

 protected:
  // Maps a range using the AddressMapper and makes sure that it was successful.
  // Uses all fields of |range|, including id and base_offset.
  bool MapRange(const Range& range, bool remove_old_mappings,
                bool allow_unaligned_jit_mappings) {
    VLOG(1) << "Mapping range at " << std::hex << range.addr
            << " with length of " << range.size << " and id " << range.id;
    return AddressMapperTestPeer::MapWithIDInternal(
        *mapper_, range.addr, range.size, range.id, range.base_offset,
        remove_old_mappings, allow_unaligned_jit_mappings);
  }

  // Tests a range that has been mapped. |expected_mapped_addr| is the starting
  // address that it should have been mapped to. This mapper will test the start
  // and end addresses of the range, as well as a bunch of addresses inside it.
  // Also checks lookup of ID and offset.
  void TestMappedRange(const Range& range, uint64_t expected_mapped_addr) {
    uint64_t mapped_addr = UINT64_MAX;

    VLOG(1) << "Testing range at " << std::hex << range.addr
            << " with length of " << std::hex << range.size;

    // Check address at the beginning of the range and at subsequent intervals.
    for (int i = 0; i < kNumRangeTestIntervals; ++i) {
      const uint64_t offset = i * (range.size / kNumRangeTestIntervals);
      uint64_t addr = range.addr + offset;
      EXPECT_TRUE(mapper_->GetMappedAddress(addr, &mapped_addr));
      EXPECT_EQ(expected_mapped_addr + offset, mapped_addr);

      uint64_t mapped_addr;
      uint64_t mapped_offset;
      uint64_t mapped_id;
      EXPECT_TRUE(mapper_->GetMappedAddressIDAndOffset(
          addr, &mapped_addr, &mapped_id, &mapped_offset));
      EXPECT_EQ(range.base_offset + offset, mapped_offset);
      EXPECT_EQ(range.id, mapped_id);
    }

    // Check address at end of the range.
    EXPECT_TRUE(
        mapper_->GetMappedAddress(range.addr + range.size - 1, &mapped_addr));
    EXPECT_EQ(expected_mapped_addr + range.size - 1, mapped_addr);
  }

  std::unique_ptr<AddressMapper> mapper_;
};

// Map one range at a time and test looking up addresses.
TEST_F(AddressMapperTest, MapSingle) {
  for (const Range& range : kMapRanges) {
    mapper_.reset(new AddressMapper);
    ASSERT_TRUE(MapRange(range, false, false));
    EXPECT_EQ(1U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
    TestMappedRange(range, 0);

    // Check addresses before the mapped range, should be invalid.
    uint64_t mapped_addr;
    EXPECT_FALSE(mapper_->GetMappedAddress(range.addr - 1, &mapped_addr));
    EXPECT_FALSE(mapper_->GetMappedAddress(range.addr - 0x100, &mapped_addr));
    EXPECT_FALSE(
        mapper_->GetMappedAddress(range.addr + range.size, &mapped_addr));
    EXPECT_FALSE(mapper_->GetMappedAddress(range.addr + range.size + 0x100,
                                           &mapped_addr));
    EXPECT_EQ(range.size, AddressMapperTestPeer::GetMaxMappedLength(*mapper_));
  }
}

// Map all the ranges at once and test looking up addresses.
TEST_F(AddressMapperTest, MapAll) {
  uint64_t size_mapped = 0;
  for (const Range& range : kMapRanges) {
    ASSERT_TRUE(MapRange(range, false, false));
    size_mapped += range.size;
  }
  EXPECT_EQ(arraysize(kMapRanges),
            AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  // Check the max mapped length in quipper space.
  EXPECT_EQ(size_mapped, AddressMapperTestPeer::GetMaxMappedLength(*mapper_));

  // For each mapped range, test addresses at the start, middle, and end.
  // Also test the address right before and after each range.
  uint64_t mapped_addr;
  for (const Range& range : kMapRanges) {
    TestMappedRange(range, GetMappedAddressFromRanges(
                               kMapRanges, arraysize(kMapRanges), range.addr));

    // Check addresses before and after the mapped range, should be invalid.
    EXPECT_FALSE(mapper_->GetMappedAddress(range.addr - 1, &mapped_addr));
    EXPECT_FALSE(mapper_->GetMappedAddress(range.addr - 0x100, &mapped_addr));
    EXPECT_FALSE(
        mapper_->GetMappedAddress(range.addr + range.size, &mapped_addr));
    EXPECT_FALSE(mapper_->GetMappedAddress(range.addr + range.size + 0x100,
                                           &mapped_addr));
  }

  // Test some addresses that are out of these ranges, should not be able to
  // get mapped addresses.
  for (uint64_t addr : kAddressesNotInRanges)
    EXPECT_FALSE(mapper_->GetMappedAddress(addr, &mapped_addr));
}

// Map all the ranges at once and test looking up IDs and offsets.
TEST_F(AddressMapperTest, MapAllWithIDsAndOffsets) {
  for (const Range& range : kMapRanges) {
    LOG(INFO) << "Mapping range at " << std::hex << range.addr
              << " with length of " << std::hex << range.size;
    ASSERT_TRUE(mapper_->MapWithID(range.addr, range.size, range.id, 0, false));
  }
  EXPECT_EQ(arraysize(kMapRanges),
            AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  // For each mapped range, test addresses at the start, middle, and end.
  // Also test the address right before and after each range.
  for (const Range& range : kMapRanges) {
    TestMappedRange(range, GetMappedAddressFromRanges(
                               kMapRanges, arraysize(kMapRanges), range.addr));
  }
}

// Test overlap detection.
TEST_F(AddressMapperTest, OverlapSimple) {
  // Map all the ranges first.
  for (const Range& range : kMapRanges)
    ASSERT_TRUE(MapRange(range, false, false));

  // Attempt to re-map each range, but offset by size / 2.
  for (const Range& range : kMapRanges) {
    Range new_range;
    new_range.addr = range.addr + range.size / 2;
    new_range.size = range.size;
    // The maps should fail because of overlap with an existing mapping.
    EXPECT_FALSE(MapRange(new_range, false, false));
  }

  // Re-map each range with the same offset.  Only this time, remove any old
  // mapped range that overlaps with it.
  for (const Range& range : kMapRanges) {
    Range new_range;
    new_range.addr = range.addr + range.size / 2;
    new_range.size = range.size;
    EXPECT_TRUE(MapRange(new_range, true, false));
    // Make sure the number of ranges is unchanged (one deleted, one added).
    EXPECT_EQ(arraysize(kMapRanges),
              AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

    // The range is shifted in real space but should still be the same in
    // quipper space.
    TestMappedRange(
        new_range, GetMappedAddressFromRanges(kMapRanges, arraysize(kMapRanges),
                                              range.addr));
  }
}

// Test mapping of a giant map that overlaps with all existing ranges.
TEST_F(AddressMapperTest, OverlapBig) {
  // A huge region that overlaps with all ranges in |kMapRanges|.
  const Range kBigRegion(0xa00, 0xff000000, 0x1234, 0);

  // Map all the ranges first.
  for (const Range& range : kMapRanges)
    ASSERT_TRUE(MapRange(range, false, false));

  // Make sure overlap is detected before removing old ranges.
  ASSERT_FALSE(MapRange(kBigRegion, false, false));
  ASSERT_TRUE(MapRange(kBigRegion, true, false));
  EXPECT_EQ(1U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  TestMappedRange(kBigRegion, 0);

  // Given the list of previously unmapped addresses, test that the ones within
  // |kBigRegion| are now mapped; for the ones that are not, test that they are
  // not mapped.
  for (uint64_t addr : kAddressesNotInRanges) {
    uint64_t mapped_addr = UINT64_MAX;
    bool map_success = mapper_->GetMappedAddress(addr, &mapped_addr);
    if (kBigRegion.contains(addr)) {
      EXPECT_TRUE(map_success);
      EXPECT_EQ(addr - kBigRegion.addr, mapped_addr);
    } else {
      EXPECT_FALSE(map_success);
    }
  }

  // Check that addresses in the originally mapped ranges no longer map to the
  // same addresses if they fall within |kBigRegion|, and don't map at all if
  // they are not within |kBigRegion|.
  for (const Range& range : kMapRanges) {
    for (uint64_t addr = range.addr; addr < range.addr + range.size;
         addr += range.size / kNumRangeTestIntervals) {
      uint64_t mapped_addr = UINT64_MAX;
      bool map_success = mapper_->GetMappedAddress(addr, &mapped_addr);
      if (kBigRegion.contains(addr)) {
        EXPECT_TRUE(map_success);
        EXPECT_EQ(addr - kBigRegion.addr, mapped_addr);
      } else {
        EXPECT_FALSE(map_success);
      }
    }
  }

  EXPECT_EQ(kBigRegion.size,
            AddressMapperTestPeer::GetMaxMappedLength(*mapper_));
}

// Test a mapping at the end of memory space.
TEST_F(AddressMapperTest, EndOfMemory) {
  // A region that extends to the end of the address space.
  const Range kEndRegion(0xffffffff00000000, 0x100000000, 0x3456, 0);

  ASSERT_TRUE(MapRange(kEndRegion, true, false));
  EXPECT_EQ(1U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  TestMappedRange(kEndRegion, 0);
}

// Test a mapping at the end of memory space when other mappings already exist.
TEST_F(AddressMapperTest, EndOfMemoryWithExistingMappings) {
  uint64_t size_mapped = 0;
  for (const Range& range : kMapRanges) {
    ASSERT_TRUE(MapRange(range, false, false));
    size_mapped += range.size;
  }

  // A region inside the end-of-memory range that should be detected as an
  // overlap and replaced when remove_old_mappings is true.
  const Range kOverlappingEndRegion(0xffffffff80000000, 0x1000, 0x1111, 0);
  ASSERT_TRUE(MapRange(kOverlappingEndRegion, false, false));
  EXPECT_EQ(arraysize(kMapRanges) + 1,
            AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  const Range kEndRegion(0xffffffff00000000, 0x100000000, 0x3456, 0);
  EXPECT_FALSE(MapRange(kEndRegion, false, false));
  ASSERT_TRUE(MapRange(kEndRegion, true, false));
  EXPECT_EQ(arraysize(kMapRanges) + 1,
            AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  TestMappedRange(kEndRegion, size_mapped);
}

// Test mapping of an out-of-bounds mapping.
TEST_F(AddressMapperTest, OutOfBounds) {
  // A region toward the end of address space that overruns the end of the
  // address space.
  const Range kOutOfBoundsRegion(0xffffffff00000000, 0x00000000, 0xccddeeff, 0);

  ASSERT_FALSE(MapRange(kOutOfBoundsRegion, false, false));
  ASSERT_FALSE(MapRange(kOutOfBoundsRegion, true, false));
  EXPECT_EQ(0, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  uint64_t mapped_addr;
  EXPECT_FALSE(
      mapper_->GetMappedAddress(kOutOfBoundsRegion.addr + 0x100, &mapped_addr));
}

// Test mapping of a region that covers the entire memory space.  Then map other
// regions over it.
TEST_F(AddressMapperTest, FullRange) {
  // A huge region that covers all of the available space.
  const Range kFullRegion(0, UINT64_MAX, 0xaabbccdd, 0);

  ASSERT_TRUE(MapRange(kFullRegion, false, false));
  size_t num_expected_ranges = 1;
  EXPECT_EQ(num_expected_ranges,
            AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  TestMappedRange(kFullRegion, 0);

  // Map some smaller ranges.
  for (const Range& range : kMapRanges) {
    // Check for collision first.
    ASSERT_FALSE(MapRange(range, false, false));
    ASSERT_TRUE(MapRange(range, true, false));

    // Make sure the number of mapped ranges has increased by two.  The mapping
    // should have split an existing range.
    num_expected_ranges += 2;
    EXPECT_EQ(num_expected_ranges,
              AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  }
}

// Test mapping of one range in the middle of an existing range. The existing
// range should be split into two to accommodate it. Also tests the use of base
// offsets.
TEST_F(AddressMapperTest, SplitRangeWithOffsetBase) {
  // Define the two ranges, with distinct IDs.
  const Range kFirstRange(0x10000, 0x4000, 0x11223344, 0x5000);
  const Range kSecondRange(0x12000, 0x1000, 0x55667788, 0);

  // As a sanity check, make sure the second range is fully contained within the
  // first range.
  EXPECT_LT(kFirstRange.addr, kSecondRange.addr);
  EXPECT_GT(kFirstRange.addr + kFirstRange.size,
            kSecondRange.addr + kSecondRange.size);

  // Map the two ranges.
  ASSERT_TRUE(MapRange(kFirstRange, true, false));
  ASSERT_TRUE(MapRange(kSecondRange, true, false));

  // The first range should have been split into two parts to make way for the
  // second range. There should be a total of three ranges.
  EXPECT_EQ(3U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  // Now make sure the mappings are correct.

  // The first range has been split up. Define the expected ranges here.
  const Range kFirstRangeHead(0x10000, 0x2000, kFirstRange.id, 0x5000);
  const Range kFirstRangeTail(0x13000, 0x1000, kFirstRange.id, 0x8000);

  // Test the two remaining parts of the first range.
  TestMappedRange(kFirstRangeHead, 0);
  TestMappedRange(kFirstRangeTail, kFirstRangeTail.addr - kFirstRangeHead.addr);

  // Test the second range normally.
  TestMappedRange(kSecondRange, kSecondRange.addr - kFirstRange.addr);
}

// Test mappings that are not aligned to mmap page boundaries.
TEST_F(AddressMapperTest, NotPageAligned) {
  mapper_.reset(new AddressMapper(0x1000));

  // Some address ranges that do not begin on a page boundary.
  const Range kUnalignedRanges[] = {
      Range(0xff000100, 0x1fff00, 0xdeadbeef, 0x100),
      Range(0x00a00180, 0x10000, 0xcafebabe, 0x180),
      Range(0x0c000300, 0x1000800, 0x900df00d, 0x4300),
      Range(0x000017f0, 0x30000, 0x9000091e, 0x7f0),
  };

  // Map the ranges.
  for (const Range& range : kUnalignedRanges)
    ASSERT_TRUE(MapRange(range, true, false));

  EXPECT_EQ(4U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  // Now make sure the mappings are correct.

  // First region is mapped as usual, except it does not start at the page
  // boundary.
  TestMappedRange(kUnalignedRanges[0], 0x00000100);

  // Second region follows at the end of the first, but notice that its length
  // is a full number of pages, which means...
  TestMappedRange(kUnalignedRanges[1], 0x00200180);

  // ... the third region starts beyond the next page boundary: 0x211000 instead
  // of 0x210000.
  TestMappedRange(kUnalignedRanges[2], 0x00211300);

  // Similarly, the fourth region starts beyond the next page boundary:
  // 0x1212000 instead of 0x1211000.
  TestMappedRange(kUnalignedRanges[3], 0x012127f0);
}

// Have one mapping in the middle of another, with a nonzero page alignment
// parameter.
TEST_F(AddressMapperTest, SplitRangeWithPageAlignment) {
  mapper_.reset(new AddressMapper(0x1000));

  // These should map just fine.
  const Range kRange0(0x3000, 0x8000, 0xdeadbeef, 0);
  const Range kRange1(0x5000, 0x2000, 0xfeedbabe, 0);

  EXPECT_TRUE(MapRange(kRange0, true, false));
  EXPECT_TRUE(MapRange(kRange1, true, false));

  EXPECT_EQ(3U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  // Determine the expected split mappings.
  const Range kRange0Head(0x3000, 0x2000, kRange0.id, 0);
  const Range kRange0Tail(0x7000, 0x4000, kRange0.id, 0x4000);

  // Everything should be mapped and split as usual.
  TestMappedRange(kRange0Head, 0);
  TestMappedRange(kRange0Tail, 0x4000);
  TestMappedRange(kRange1, 0x2000);
}

// Have one mapping in the middle of another, with a nonzero page alignment
// parameter. The overlapping region will not be aligned to page boundaries.
TEST_F(AddressMapperTest, MisalignedSplitRangeWithPageAlignment) {
  mapper_.reset(new AddressMapper(0x1000));

  const Range kRange0(0x3000, 0x8000, 0xdeadbeef, 0);
  const Range kMisalignedRange(0x4800, 0x2000, 0xfeedbabe, 0);

  EXPECT_TRUE(MapRange(kRange0, true, false));
  // The misaligned mapping should not find enough space to split the existing
  // range. It is not allowed to move the existing mapping.
  EXPECT_FALSE(MapRange(kMisalignedRange, true, false));
  EXPECT_EQ(1U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  TestMappedRange(kRange0, 0);
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
}

// Have one mapping in the middle of another, with a nonzero page alignment
// parameter. The overlapping region will not be aligned to page boundaries.
TEST_F(AddressMapperTest, MisalignedSplitRangeWithJitSupport) {
  mapper_.reset(new AddressMapper(0x1000));

  const Range kRange0(0x3000, 0x8000, 0xdeadbeef, 0x0);
  const Range kJittedRange(0x4800, 0x200, 0xffffffff, 0x10000);

  EXPECT_TRUE(MapRange(kRange0, true, false));
  // With JIT support enabled, even unaligned ranges can split existing ranges.
  EXPECT_TRUE(MapRange(kJittedRange, true, true));

  EXPECT_EQ(3U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));

  // Everything should be mapped and split as usual.
  const Range kRange0Head(0x3000, 0x1800, kRange0.id, 0x0);
  const Range kRange0Tail(0x6800, 0x1200, kRange0.id, 0x3800);

  TestMappedRange(kRange0Head, 0);
  TestMappedRange(kJittedRange, 0x2800);
  TestMappedRange(kRange0Tail, 0x5800);
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
}

// Verify best-fit hole selection and coalescing of adjacent unmapped gaps.
TEST_F(AddressMapperTest, BestFitHoleReuseAndCoalescing) {
  mapper_ = std::make_unique<AddressMapper>(0x1000);

  // Map 5 ranges: [0..4K), [4K..20K), [20K..24K), [24K..32K), [32K..36K).
  const Range r0(0x100000, 0x1000, 0, 0);
  const Range r1(0x200000, 0x4000, 1, 0);  // mapped at [0x1000, 0x5000)
  const Range r2(0x300000, 0x1000, 2, 0);  // mapped at [0x5000, 0x6000)
  const Range r3(0x400000, 0x2000, 3, 0);  // mapped at [0x6000, 0x8000)
  const Range r4(0x500000, 0x1000, 4, 0);  // mapped at [0x8000, 0x9000)
  for (const Range& r : {r0, r1, r2, r3, r4}) {
    ASSERT_TRUE(MapRange(r, true, false));
  }

  // Overwrite r1 with a larger range (0x6000), leaving a 0x4000 hole at 0x1000,
  // and overwrite r3 with a larger range (0x6000), leaving a 0x2000 hole at
  // 0x6000.
  const Range r1_big(0x200000, 0x6000, 11, 0);
  const Range r3_big(0x400000, 0x6000, 13, 0);
  ASSERT_TRUE(MapRange(r1_big, true, false));
  ASSERT_TRUE(MapRange(r3_big, true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // A 0x2000 mapping should pick the best-fit 0x2000 hole at 0x6000 rather than
  // splitting the 0x4000 hole at 0x1000.
  const Range fit_small(0x600000, 0x2000, 14, 0);
  ASSERT_TRUE(MapRange(fit_small, true, false));
  TestMappedRange(fit_small, 0x6000);

  // Now unmap r2 (0x5000..0x6000) and fit_small (0x6000..0x8000) by replacing
  // them with larger mappings that won't fit in the freed spots, coalescing
  // [0x1000, 0x5000) + [0x5000, 0x6000) + [0x6000, 0x8000) into a single 0x7000
  // gap at 0x1000.
  ASSERT_TRUE(MapRange(Range(0x300000, 0x8000, 22, 0), true, false));
  ASSERT_TRUE(MapRange(Range(0x600000, 0x8000, 24, 0), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  const Range fit_coalesced(0x700000, 0x7000, 25, 0);
  ASSERT_TRUE(MapRange(fit_coalesced, true, false));
  TestMappedRange(fit_coalesced, 0x1000);
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
}

// Verify many non-page-aligned, sub-page mappings (e.g. BPF JIT regions) with
// overwrites, unmaps, and alignment-sliver coalescing.
TEST_F(AddressMapperTest, NonPageAlignedSubPageMappings) {
  constexpr uint64_t kPageMask = 0xfff;
  mapper_ = std::make_unique<AddressMapper>(0x1000);

  // Mimic BPF JIT mappings: unaligned starts and sub-page / unaligned lengths.
  std::vector<Range> ranges;
  uint64_t real_cursor = UINT64_C(0xffffffffc0000090);
  const uint64_t lengths[] = {0xe6, 0x5c7, 0x7561, 0x120, 0xf80, 0x230, 0x1100};
  for (int i = 0; i < 200; ++i) {
    uint64_t len = lengths[i % arraysize(lengths)];
    ranges.emplace_back(real_cursor, len, i + 1, 0);
    ASSERT_TRUE(MapRange(ranges.back(), true, false));
    real_cursor += len + 0x137;
  }
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // Verify every range preserves its page offset and looks up cleanly.
  for (const Range& r : ranges) {
    uint64_t mapped_addr = 0;
    uint64_t id = 0;
    uint64_t offset = 0;
    ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(r.addr, &mapped_addr, &id,
                                                     &offset));
    EXPECT_EQ(r.addr & kPageMask, mapped_addr & kPageMask);
    EXPECT_EQ(r.id, id);
    EXPECT_EQ(0U, offset);
  }

  // Overwrite a contiguous span covering half of the unaligned mappings with a
  // single large page-aligned mapping, forcing coalescing of all the tiny
  // alignment slivers in between.
  const uint64_t span_start = ranges[20].addr & ~kPageMask;
  const uint64_t span_end =
      ((ranges[120].addr + ranges[120].size) + kPageMask) & ~kPageMask;
  const Range big_replacement(span_start, span_end - span_start, 9999, 0x1000);
  ASSERT_TRUE(MapRange(big_replacement, true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  uint64_t mapped_addr = 0;
  uint64_t id = 0;
  uint64_t offset = 0;
  ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(big_replacement.addr,
                                                   &mapped_addr, &id, &offset));
  EXPECT_EQ(0U, mapped_addr & kPageMask);
  EXPECT_EQ(big_replacement.id, id);
  EXPECT_EQ(big_replacement.base_offset, offset);

  const uint64_t span_last = span_end - 1;
  ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(span_last, &mapped_addr, &id,
                                                   &offset));
  EXPECT_EQ(big_replacement.id, id);
  EXPECT_EQ(big_replacement.base_offset + (span_last - span_start), offset);

  for (const Range& r : ranges) {
    if (r.addr + r.size <= span_start || r.addr >= span_end) {
      ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(r.addr, &mapped_addr,
                                                       &id, &offset));
      EXPECT_EQ(r.addr & kPageMask, mapped_addr & kPageMask);
      EXPECT_EQ(r.id, id);
      EXPECT_EQ(0U, offset);
    } else if (r.addr >= span_start && r.addr + r.size <= span_end) {
      ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(r.addr, &mapped_addr,
                                                       &id, &offset));
      EXPECT_EQ(big_replacement.id, id);
      EXPECT_EQ(big_replacement.base_offset + (r.addr - span_start), offset);
    }
  }
}

// Verify hole reuse succeeds when the tail of quipper space reaches UINT64_MAX
// and has zero unmapped space left after the last mapping.
TEST_F(AddressMapperTest, ReuseSpaceWhenTailIsFull) {
  mapper_ = std::make_unique<AddressMapper>(0);
  ASSERT_TRUE(MapRange(Range(0, UINT64_MAX, 1, 0), true, false));

  // Split into [0, 0x10000), [0x10000, 0x11000), [0x11000, 0x12000),
  // [0x12000, 0x13000), and [0x13000, UINT64_MAX). The last range still
  // reaches UINT64_MAX so the tail has 0 bytes of free space after it.
  ASSERT_TRUE(MapRange(Range(0x10000, 0x1000, 2, 0), true, false));
  ASSERT_TRUE(MapRange(Range(0x12000, 0x1000, 3, 0), true, false));

  // Overwrite across the boundary of [0x10000, 0x11000) and [0x11000, 0x12000),
  // deleting both to create a free hole while [0x13000, UINT64_MAX) remains
  // mapped.
  ASSERT_TRUE(MapRange(Range(0x10800, 0x1000, 4, 0), true, false));
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  uint64_t mapped_addr = 0;
  EXPECT_TRUE(mapper_->GetMappedAddress(0x10800, &mapped_addr));
  EXPECT_EQ(0x10000U, mapped_addr);
}

// Verify copy-constructed and copy-assigned AddressMapper instances are
// independent (used by PerfParser copy-on-write on FORK).
TEST_F(AddressMapperTest, CopyConstructorIndependent) {
  mapper_ = std::make_unique<AddressMapper>(0x1000);
  ASSERT_TRUE(MapRange(Range(0x10000, 0x4000, 1, 0), true, false));
  ASSERT_TRUE(MapRange(Range(0x20100, 0x300, 2, 0x100), true, false));

  AddressMapper copy(*mapper_);
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(copy));

  // Mutate the copy: split range 1 and overwrite range 2.
  ASSERT_TRUE(copy.MapWithID(0x11000, 0x1000, 3, 0, false));
  ASSERT_TRUE(copy.MapWithID(0x20000, 0x2000, 4, 0, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(copy));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // Original must be unchanged.
  EXPECT_EQ(2U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  EXPECT_EQ(4U, AddressMapperTestPeer::GetNumMappedRanges(copy));
  uint64_t mapped_addr = 0;
  uint64_t id = 0;
  uint64_t offset = 0;
  ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(0x11000, &mapped_addr, &id,
                                                   &offset));
  EXPECT_EQ(1U, id);
  ASSERT_TRUE(
      copy.GetMappedAddressIDAndOffset(0x11000, &mapped_addr, &id, &offset));
  EXPECT_EQ(3U, id);

  // Also verify copy assignment produces an independent copy.
  AddressMapper assigned(0);
  assigned = *mapper_;
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(assigned));
  ASSERT_TRUE(assigned.MapWithID(0x30000, 0x1000, 5, 0, false));
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(assigned));
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
  EXPECT_EQ(2U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  EXPECT_EQ(3U, AddressMapperTestPeer::GetNumMappedRanges(assigned));
}

// Verify repeated overwrites reuse space without growing quipper space
// unboundedly.
TEST_F(AddressMapperTest, OverwriteChurnReusesSpace) {
  mapper_ = std::make_unique<AddressMapper>(0x1000);
  constexpr uint64_t kNumRanges = 2000;
  for (uint64_t i = 0; i < kNumRanges; ++i) {
    ASSERT_TRUE(
        MapRange(Range(0x100000 + i * 0x4000, 0x2000, i, 0), true, false));
  }
  const uint64_t initial_span =
      AddressMapperTestPeer::GetMaxMappedLength(*mapper_);

  // Repeatedly overwrite existing ranges with overlapping same-sized ranges.
  for (uint64_t round = 0; round < 5; ++round) {
    for (uint64_t i = 0; i < kNumRanges; ++i) {
      uint64_t addr = 0x100000 + i * 0x4000 + ((round & 1) ? 0 : 0x1000);
      ASSERT_TRUE(MapRange(Range(addr, 0x2000, (round + 1) * kNumRanges + i, 0),
                           true, false));
    }
  }
  EXPECT_EQ(kNumRanges, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  EXPECT_LE(AddressMapperTestPeer::GetMaxMappedLength(*mapper_),
            initial_span + 0x4000);
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
}

// Verify rejecting a range whose size + page_offset exceeds UINT64_MAX leaves
// existing overlapping mappings intact, while the exact UINT64_MAX - offset
// boundary succeeds.
TEST_F(AddressMapperTest, RejectSizePlusPageOffsetOverflowPreservesState) {
  mapper_ = std::make_unique<AddressMapper>(0x1000);
  const Range kExisting(0x10000, 0x4000, 1, 0x500);
  ASSERT_TRUE(MapRange(kExisting, true, false));

  // real_addr + size - 1 == UINT64_MAX passes real-space overflow check, but
  // size + page_offset (0x100) overflows UINT64_MAX.
  EXPECT_FALSE(MapRange(Range(0x100, UINT64_MAX - 0xff, 2, 0), true, false));
  EXPECT_EQ(1U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  TestMappedRange(kExisting, 0);
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // Exact boundary: size + page_offset == UINT64_MAX succeeds.
  EXPECT_TRUE(MapRange(Range(0x100, UINT64_MAX - 0x100, 3, 0), true, false));
  EXPECT_EQ(1U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
}

// Verify allocation fails cleanly when quipper space [0, UINT64_MAX) is full
// and the new mapping does not overlap any existing real-space range.
TEST_F(AddressMapperTest, RejectWhenQuipperSpaceExhausted) {
  mapper_ = std::make_unique<AddressMapper>(0);
  ASSERT_TRUE(MapRange(Range(0, UINT64_MAX, 1, 0), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // [UINT64_MAX, UINT64_MAX] does not intersect [0, UINT64_MAX - 1], so no
  // existing range is unmapped and no quipper space remains.
  EXPECT_FALSE(MapRange(Range(UINT64_MAX, 1, 2, 0), true, false));
  EXPECT_EQ(1U, AddressMapperTestPeer::GetNumMappedRanges(*mapper_));
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
}

// Verify prefix-only, suffix-only, unaligned-old-range, and end-of-64-bit-space
// aligned splits in SplitAndMap.
TEST_F(AddressMapperTest, OneSidedAndEndOfSpaceSplits) {
  mapper_ = std::make_unique<AddressMapper>(0x1000);

  // Prefix split (gap_before == 0, gap_after > 0).
  ASSERT_TRUE(MapRange(Range(0x10000, 0x6000, 1, 0x100), true, false));
  ASSERT_TRUE(MapRange(Range(0x10000, 0x2000, 2, 0x500), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
  TestMappedRange(Range(0x10000, 0x2000, 2, 0x500), 0);
  TestMappedRange(Range(0x12000, 0x4000, 1, 0x2100), 0x2000);

  // Suffix split (gap_before > 0, gap_after == 0).
  ASSERT_TRUE(MapRange(Range(0x14000, 0x2000, 3, 0x900), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
  TestMappedRange(Range(0x12000, 0x2000, 1, 0x2100), 0x2000);
  TestMappedRange(Range(0x14000, 0x2000, 3, 0x900), 0x4000);

  // Aligned split inside an unaligned old_range (both split points aligned).
  ASSERT_TRUE(MapRange(Range(0x20300, 0x4000, 4, 0x300), true, false));
  ASSERT_TRUE(MapRange(Range(0x21000, 0x2000, 5, 0), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
  TestMappedRange(Range(0x20300, 0xd00, 4, 0x300), 0x6300);
  TestMappedRange(Range(0x21000, 0x2000, 5, 0), 0x7000);
  TestMappedRange(Range(0x23000, 0x1300, 4, 0x3000), 0x9000);

  // Suffix split of a range whose end reaches 2^64 (real_addr + size wraps).
  ASSERT_TRUE(
      MapRange(Range(UINT64_C(0xffffffff00000000), UINT64_C(0x100000000), 6, 0),
               true, false));
  ASSERT_TRUE(MapRange(
      Range(UINT64_C(0xffffffff80000000), UINT64_C(0x80000000), 7, 0x4000),
      true, false));
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  uint64_t mapped_addr = 0;
  uint64_t id = 0;
  uint64_t offset = 0;
  ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(UINT64_C(0xffffffff00000000),
                                                   &mapped_addr, &id, &offset));
  EXPECT_EQ(6U, id);
  EXPECT_EQ(0U, offset);
  ASSERT_TRUE(mapper_->GetMappedAddressIDAndOffset(UINT64_MAX, &mapped_addr,
                                                   &id, &offset));
  EXPECT_EQ(7U, id);
  EXPECT_EQ(UINT64_C(0x4000) + UINT64_C(0x7fffffff), offset);
}

// Verify equal-usable-size lowest-address tie-breaking, exact alignment_padding
// vs alignment_padding + 1 sliver usability, unaligned-gap reuse for unaligned
// mappings, and coalescing of zero-usable-size slivers.
TEST_F(AddressMapperTest, BestFitTieBreakingAndUnalignedGapReuse) {
  // Part 1: Lowest-address tie-breaking between equal usable_size holes.
  mapper_ = std::make_unique<AddressMapper>(0x1000);
  ASSERT_TRUE(MapRange(Range(0x10000, 0x1000, 0, 0), true, false));  // [0, 1K)
  ASSERT_TRUE(MapRange(Range(0x20000, 0x2000, 1, 0), true, false));  // [1K, 3K)
  ASSERT_TRUE(MapRange(Range(0x30000, 0x1000, 2, 0), true, false));  // [3K, 4K)
  ASSERT_TRUE(MapRange(Range(0x40000, 0x2000, 3, 0), true, false));  // [4K, 6K)
  ASSERT_TRUE(MapRange(Range(0x50000, 0x1000, 4, 0), true, false));  // [6K, 7K)

  // Free the higher-address hole [0x4000, 0x6000) first, then [0x1000, 0x3000).
  ASSERT_TRUE(MapRange(Range(0x40000, 0x4000, 13, 0), true, false));
  ASSERT_TRUE(MapRange(Range(0x20000, 0x4000, 11, 0), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  const Range tie_first(0x60000, 0x2000, 20, 0);
  const Range tie_second(0x70000, 0x2000, 21, 0);
  ASSERT_TRUE(MapRange(tie_first, true, false));
  ASSERT_TRUE(MapRange(tie_second, true, false));
  TestMappedRange(tie_first, 0x1000);
  TestMappedRange(tie_second, 0x4000);
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // Part 2: alignment_padding vs alignment_padding + 1 sliver boundary,
  // unaligned-gap reuse, and zero-usable-size sliver coalescing.
  mapper_ = std::make_unique<AddressMapper>(0x1000);
  // [0x0, 0x100) leaves tail [0x100, UINT64_MAX) (alignment_padding = 0xf00).
  ASSERT_TRUE(MapRange(Range(0x100000, 0x100, 1, 0), true, false));
  // Maps at [0x1001, 0x2001), leaving sliver [0x100, 0x1001) with
  // gap_size = 0xf01 == alignment_padding + 1 (usable_size == 1).
  ASSERT_TRUE(MapRange(Range(0x200001, 0x1000, 2, 0), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // A 1-byte aligned range must reuse [0x100, 0x1001) at 0x1000, shrinking the
  // sliver to [0x100, 0x1000) (gap_size == alignment_padding, usable_size = 0).
  const Range one_byte_in_sliver(0x300000, 1, 3, 0);
  ASSERT_TRUE(MapRange(one_byte_in_sliver, true, false));
  TestMappedRange(one_byte_in_sliver, 0x1000);
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // [0x100, 0x1000) now has usable_size == 0, so another 1-byte aligned range
  // cannot fit there and lands at 0x3000 (leaving [0x2001, 0x3000), usable =
  // 0).
  const Range one_byte_after_sliver(0x400000, 1, 4, 0);
  ASSERT_TRUE(MapRange(one_byte_after_sliver, true, false));
  TestMappedRange(one_byte_after_sliver, 0x3000);
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // Map at [0x4200, 0x4300), leaving unaligned-start gap [0x3001, 0x4200)
  // (usable_size == 0x200). An unaligned range with page_offset = 0x80 and
  // size = 0x180 (required_size == 0x200) must reuse it at 0x4080.
  ASSERT_TRUE(MapRange(Range(0x500200, 0x100, 5, 0), true, false));
  const Range unaligned_in_gap(0x600080, 0x180, 6, 0);
  ASSERT_TRUE(MapRange(unaligned_in_gap, true, false));
  TestMappedRange(unaligned_in_gap, 0x4080);
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));

  // Unmap [0x1001, 0x2001) by overwriting with a larger range, coalescing it
  // with the zero-usable-size sliver [0x2001, 0x3000) into [0x1001, 0x3000)
  // (usable_size == 0x1000), then verify a 0x1000 range reuses it at 0x2000.
  ASSERT_TRUE(MapRange(Range(0x200000, 0x4000, 7, 0), true, false));
  ASSERT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
  const Range reuse_coalesced_sliver(0x700000, 0x1000, 8, 0);
  ASSERT_TRUE(MapRange(reuse_coalesced_sliver, true, false));
  TestMappedRange(reuse_coalesced_sliver, 0x2000);
  EXPECT_TRUE(AddressMapperTestPeer::VerifyInvariants(*mapper_));
}

}  // namespace quipper
