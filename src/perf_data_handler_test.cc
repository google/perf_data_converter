/*
 * Copyright (c) 2016, Google Inc.
 * All rights reserved.
 * Use of this source code is governed by a BSD-style license that can be
 * found in the LICENSE file.
 */

#include "src/perf_data_handler.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include "src/path_matching.h"
#include "src/quipper/arm_spe_decoder.h"
#include "src/quipper/binary_data_utils.h"
#include "src/quipper/kernel/perf_event.h"
#include "src/quipper/kernel/perf_internals.h"
#include "src/quipper/perf_buildid.h"
#include "src/quipper/test_utils.h"

using BranchStackEntry = quipper::PerfDataProto::BranchStackEntry;

namespace perftools {

TEST(PathMatching, DeletedSharedObjectMatching) {
  const std::vector<std::string> paths = {
      "lib.so.v1(deleted)",
      "lib.so.v1(deleted)junk",
      "lib.so (deleted)",
      "lib.so_junk_(deleted)",
      "lib.so   .so junk_(deleted)",
  };
  for (const auto& path : paths) {
    ASSERT_TRUE(IsDeletedSharedObject(path));
  }
}

TEST(PathMatching, DeletedSharedObjectNotMatching) {
  const std::vector<std::string> paths = {
      "abc",
      "lib.so ",
      "lib.so(deleted)",
      ".so (deleted)",
      "lib.sojunk(deleted)",
      "",
  };

  for (const auto& path : paths) {
    ASSERT_FALSE(IsDeletedSharedObject(path));
  }
}

TEST(PathMatching, VersionedSharedObjectMatching) {
  const std::vector<std::string> paths = {
      "lib.so.",
      "lib.so.abc",
      "lib.so.1",
      "lib.so.v1",
  };
  for (const auto& path : paths) {
    ASSERT_TRUE(IsVersionedSharedObject(path));
  }
}

TEST(PathMatching, VersionedSharedObjectNotMatching) {
  const std::vector<std::string> paths = {
      "abc", "lib.so(deleted)", ".so.v1", ".so.", "",
  };
  for (const auto& path : paths) {
    ASSERT_FALSE(IsDeletedSharedObject(path));
  }
}

class PerfDataHandlerTest : public ::testing::Test {
 protected:
  PerfDataHandlerTest() {}
};

class TestPerfDataHandler : public PerfDataHandler {
 public:
  TestPerfDataHandler(
      std::vector<std::vector<BranchStackEntry>> expected_branch_stack,
      std::unordered_map<std::string, std::string>
          expected_filename_to_build_id)
      : expected_branch_stack_sequence_(std::move(expected_branch_stack)),
        expected_filename_to_build_id_(
            std::move(expected_filename_to_build_id)) {}
  TestPerfDataHandler(const TestPerfDataHandler&) = delete;
  TestPerfDataHandler& operator=(const TestPerfDataHandler&) = delete;
  ~TestPerfDataHandler() override {}

  // Callbacks for PerfDataHandler
  bool Sample(const SampleContext& sample) override {
    seen_sample_events_.push_back(sample.sample);
    if (sample.addr_mapping != nullptr) {
      const Mapping* m = sample.addr_mapping;
      seen_addr_mappings_.push_back(std::unique_ptr<Mapping>(
          new Mapping(m->filename, m->build_id, m->start, m->limit,
                      m->file_offset, m->filename_md5_prefix)));
    } else {
      seen_addr_mappings_.push_back(nullptr);
    }

    // If the expected branch stack sequence is not empty, then check it for
    // each sample.
    if (!expected_branch_stack_sequence_.empty()) {
      const std::vector<BranchStackEntry>& expected_branch_stack =
          expected_branch_stack_sequence_[seen_sample_events_.size() - 1];
      EXPECT_EQ(expected_branch_stack.size(), sample.branch_stack.size());
      for (size_t i = 0; i < sample.branch_stack.size(); i++) {
        CheckBranchEquality(expected_branch_stack[i], sample.branch_stack[i]);
      }
    }

    if (sample.spe.is_spe) {
      seen_arm_spe_records_.push_back(sample.spe.record);
    }

    return true;
  }
  void Comm(const CommContext& comm) override {}
  void MMap(const MMapContext& mmap) override {
    seen_mmap_filenames_.insert(mmap.mapping->filename);
    std::string actual_build_id = mmap.mapping->build_id.value;
    std::string actual_filename = mmap.mapping->filename;
    const auto expected_build_id_it =
        expected_filename_to_build_id_.find(actual_filename);
    if (expected_build_id_it != expected_filename_to_build_id_.end()) {
      EXPECT_EQ(actual_build_id, expected_build_id_it->second)
          << "Build ID mismatch for the filename " << actual_filename;
      seen_filenames_.insert(actual_filename);
    }
  }

  void CheckSeenFilenames() {
    EXPECT_EQ(expected_filename_to_build_id_.size(), seen_filenames_.size());
    for (auto const& filename : seen_filenames_) {
      EXPECT_TRUE(expected_filename_to_build_id_.find(filename) !=
                  expected_filename_to_build_id_.end());
    }
  }

  void CheckNotEmptyFilenames() {
    EXPECT_EQ(1, seen_filenames_.size());
    for (auto const& filename : seen_filenames_) {
      EXPECT_TRUE(expected_filename_to_build_id_.find(filename) !=
                  expected_filename_to_build_id_.end());
    }
  }

  const std::unordered_set<std::string>& SeenMMapFilenames() const {
    return seen_mmap_filenames_;
  }

  const std::vector<std::unique_ptr<Mapping>>& SeenAddrMappings() const {
    return seen_addr_mappings_;
  }

  const std::vector<quipper::PerfDataProto::SampleEvent>& SeenSampleEvents()
      const {
    return seen_sample_events_;
  }

  const std::vector<quipper::ArmSpeDecoder::Record>& SeenArmSpeRecords() const {
    return seen_arm_spe_records_;
  }

 private:
  // Ensure necessary information contained in the BranchStackEntry is also
  // present in the resulting profile.
  void CheckBranchEquality(BranchStackEntry expected, BranchStackPair actual) {
    EXPECT_EQ(expected.from_ip(), actual.from.ip);
    EXPECT_EQ(expected.to_ip(), actual.to.ip);
    EXPECT_EQ(expected.mispredicted(), actual.mispredicted);
    EXPECT_EQ(expected.predicted(), actual.predicted);
    EXPECT_EQ(expected.in_transaction(), actual.in_transaction);
    EXPECT_EQ(expected.abort(), actual.abort);
    EXPECT_EQ(expected.cycles(), actual.cycles);
  }
  std::vector<std::vector<BranchStackEntry>> expected_branch_stack_sequence_;
  std::unordered_map<std::string, std::string> expected_filename_to_build_id_;
  std::unordered_set<std::string> seen_filenames_;
  std::unordered_set<std::string> seen_mmap_filenames_;
  std::vector<std::unique_ptr<Mapping>> seen_addr_mappings_;
  std::vector<quipper::PerfDataProto::SampleEvent> seen_sample_events_;
  std::vector<quipper::ArmSpeDecoder::Record> seen_arm_spe_records_;
};

TEST(PerfDataHandlerTest, KernelBuildIdWithDifferentFilename) {
  const int kHexCharsPerByte = 2;
  quipper::PerfDataProto proto;
  // Add a guest kernel build id.
  auto* build_id = proto.add_build_ids();
  build_id->set_misc(quipper::PERF_RECORD_MISC_GUEST_KERNEL);
  build_id->set_pid(-1);
  build_id->set_filename("[guest.kernel.kallsyms]");
  build_id->set_filename_md5_prefix(
      quipper::Md5Prefix("[guest.kernel.kallsyms]"));

  std::string guest_kernel_build_id = "27357e645f";
  uint8_t guest_kernel_build_id_bytes[quipper::kBuildIDArraySize];
  ASSERT_TRUE(quipper::HexStringToRawData(guest_kernel_build_id,
                                          guest_kernel_build_id_bytes,
                                          sizeof(guest_kernel_build_id_bytes)));
  build_id->set_build_id_hash(guest_kernel_build_id_bytes,
                              guest_kernel_build_id.size() / kHexCharsPerByte);

  // Add kernel build id with a different filename.
  build_id = proto.add_build_ids();
  build_id->set_misc(quipper::PERF_RECORD_MISC_KERNEL);
  build_id->set_pid(-1);
  build_id->set_filename("kernel");
  build_id->set_filename_md5_prefix(quipper::Md5Prefix("kernel"));

  std::string kernel_build_id = "17937e648e";
  uint8_t kernel_build_id_bytes[quipper::kBuildIDArraySize];
  ASSERT_TRUE(quipper::HexStringToRawData(
      kernel_build_id, kernel_build_id_bytes, sizeof(kernel_build_id_bytes)));
  build_id->set_build_id_hash(kernel_build_id_bytes,
                              kernel_build_id.size() / kHexCharsPerByte);

  // Add a non-kernel build id.
  build_id = proto.add_build_ids();
  build_id->set_misc(quipper::PERF_RECORD_MISC_USER);
  build_id->set_pid(7568);
  build_id->set_filename("chrome");
  build_id->set_filename_md5_prefix(quipper::Md5Prefix("chrome"));

  std::string chrome_build_id = "cac4b36db4d0";
  uint8_t chrome_build_id_bytes[quipper::kBuildIDArraySize];
  ASSERT_TRUE(quipper::HexStringToRawData(
      chrome_build_id, chrome_build_id_bytes, sizeof(chrome_build_id_bytes)));
  build_id->set_build_id_hash(chrome_build_id_bytes,
                              chrome_build_id.size() / kHexCharsPerByte);

  // Add MMaps for kernel and non-kernel filenames.
  auto* mmap_event = proto.add_events()->mutable_mmap_event();
  mmap_event->set_filename("[kernel.kallsyms]");
  mmap_event->set_pid(100);
  mmap_event->set_tid(100);
  mmap_event->set_start(0);
  mmap_event->set_len(20000);
  mmap_event->set_pgoff(4000);

  mmap_event = proto.add_events()->mutable_mmap_event();
  mmap_event->set_filename("chrome");
  mmap_event->set_pid(100);
  mmap_event->set_tid(100);
  mmap_event->set_start(1000);
  mmap_event->set_len(1000);
  mmap_event->set_pgoff(0);

  mmap_event = proto.add_events()->mutable_mmap_event();
  mmap_event->set_filename("unknown");
  mmap_event->set_pid(3400);
  mmap_event->set_tid(3400);
  mmap_event->set_start(2000);
  mmap_event->set_len(1000);
  mmap_event->set_pgoff(0);

  // Map of expected filenames to buildids. Unknown is expected not to have a
  // build id. Since the guest kernel doesn't have a mapping, it is not expected
  // to appear in the MMap() call.
  std::unordered_map<std::string, std::string> expected_filename_to_build_id;
  expected_filename_to_build_id["[kernel.kallsyms]"] = "17937e648e";
  expected_filename_to_build_id["chrome"] = "cac4b36db4d0";

  TestPerfDataHandler handler({}, expected_filename_to_build_id);
  PerfDataHandler::Process(proto, &handler);
  handler.CheckSeenFilenames();
}

TEST(PerfDataHandlerTest, SampleBranchStackMatches) {
  quipper::PerfDataProto proto;

  // File attrs are required for sample event processing.
  uint64_t file_attr_id = 0;
  auto* file_attr = proto.add_file_attrs();
  file_attr->add_ids(file_attr_id);

  auto* sample_event = proto.add_events()->mutable_sample_event();
  sample_event->set_ip(123);
  sample_event->set_pid(5805);
  sample_event->set_tid(5805);
  sample_event->set_sample_time_ns(456);
  sample_event->set_period(1);
  sample_event->set_id(file_attr_id);
  auto* entry = sample_event->add_branch_stack();
  std::vector<BranchStackEntry> branch_stack;

  // Create 2 branch stack entries.
  entry->set_from_ip(101);
  entry->set_to_ip(102);
  entry->set_mispredicted(false);
  entry->set_predicted(true);
  entry->set_in_transaction(false);
  entry->set_abort(false);
  entry->set_cycles(4);
  branch_stack.push_back(*entry);

  entry = sample_event->add_branch_stack();
  entry->set_from_ip(103);
  entry->set_to_ip(104);
  entry->set_mispredicted(false);
  entry->set_predicted(true);
  entry->set_in_transaction(false);
  entry->set_abort(false);
  entry->set_cycles(5);
  branch_stack.push_back(*entry);

  TestPerfDataHandler handler({branch_stack},
                              std::unordered_map<std::string, std::string>());
  PerfDataHandler::Process(proto, &handler);
}

TEST(PerfDataHandlerTest, AddressMappingIsSet) {
  quipper::PerfDataProto proto;

  // File attrs are required for sample event processing.
  uint64_t file_attr_id = 0;
  auto* file_attr = proto.add_file_attrs();
  file_attr->add_ids(file_attr_id);

  // Add a couple of mapping events, one includes the data address.
  auto mmap_event = proto.add_events()->mutable_mmap_event();
  mmap_event->set_filename("/foo/bar");
  mmap_event->set_pid(100);
  mmap_event->set_tid(100);
  mmap_event->set_start(0x1000);
  mmap_event->set_len(0x1000);
  mmap_event->set_pgoff(0);

  mmap_event = proto.add_events()->mutable_mmap_event();
  mmap_event->set_filename("/foo/baz");
  mmap_event->set_pid(100);
  mmap_event->set_tid(100);
  mmap_event->set_start(0x3000);
  mmap_event->set_len(0x1000);
  mmap_event->set_pgoff(0x1000);

  // Add sample events without and with data addresses.
  auto* sample_event = proto.add_events()->mutable_sample_event();
  sample_event->set_ip(123);
  sample_event->set_pid(100);
  sample_event->set_tid(100);
  // This event has no data address.
  sample_event->set_sample_time_ns(456);
  sample_event->set_period(1);
  sample_event->set_id(file_attr_id);

  sample_event = proto.add_events()->mutable_sample_event();
  sample_event->set_ip(300);
  sample_event->set_pid(100);
  sample_event->set_tid(100);
  sample_event->set_addr(0x3100);
  sample_event->set_sample_time_ns(567);
  sample_event->set_period(1);
  sample_event->set_id(file_attr_id);

  TestPerfDataHandler handler({},
                              std::unordered_map<std::string, std::string>{});
  PerfDataHandler::Process(proto, &handler);
  auto& addr_mappings = handler.SeenAddrMappings();
  // We expect two elements, one nullptr and the other with /foo/baz info.
  EXPECT_EQ(2u, addr_mappings.size());
  EXPECT_EQ(nullptr, addr_mappings[0]);
  const PerfDataHandler::Mapping* mapping = addr_mappings[1].get();
  ASSERT_TRUE(mapping != nullptr);
  EXPECT_EQ("/foo/baz", mapping->filename);
  EXPECT_EQ(0x3000, mapping->start);
  EXPECT_EQ(0x4000, mapping->limit);
  EXPECT_EQ(0x1000, mapping->file_offset);
}

TEST(PerfDataHandlerTest, MappingBuildIdAndSourceAreSet) {
  quipper::PerfDataProto proto;

  // File attrs are required for sample event processing.
  uint64_t file_attr_id = 0;
  auto* file_attr = proto.add_file_attrs();
  file_attr->add_ids(file_attr_id);

  // Add a buildid-mmap event.
  auto* mmap_event = proto.add_events()->mutable_mmap_event();
  mmap_event->set_filename("/usr/lib/foo");
  mmap_event->set_pid(100);
  mmap_event->set_tid(100);
  mmap_event->set_start(0x1000);
  mmap_event->set_len(0x500);
  mmap_event->set_pgoff(0);
  mmap_event->set_build_id("abcdef0001");

  // Add a non-buildid-mmap event.
  mmap_event = proto.add_events()->mutable_mmap_event();
  mmap_event->set_filename("/usr/lib/foo");
  mmap_event->set_pid(100);
  mmap_event->set_tid(100);
  mmap_event->set_start(0x3000);
  mmap_event->set_len(0x500);
  mmap_event->set_pgoff(0x1000);

  // Add a sample event whose address is in the range of the first mmap.
  auto* sample_event = proto.add_events()->mutable_sample_event();
  sample_event->set_ip(200);
  sample_event->set_pid(100);
  sample_event->set_tid(100);
  sample_event->set_addr(0x1010);

  // Add a sample event whose address is in the range of the second mmap.
  sample_event = proto.add_events()->mutable_sample_event();
  sample_event->set_ip(200);
  sample_event->set_pid(100);
  sample_event->set_tid(100);
  sample_event->set_addr(0x3010);

  TestPerfDataHandler handler({},
                              std::unordered_map<std::string, std::string>{});
  PerfDataHandler::Process(proto, &handler);
  auto& mappings = handler.SeenAddrMappings();

  // Expect mmap events have their build ID and sources set.
  EXPECT_EQ(mappings[0]->build_id.value, "abcdef0001");
  EXPECT_EQ(mappings[0]->build_id.source, kBuildIdMmapDiffFilename);
  EXPECT_EQ(mappings[1]->build_id.value, "");
  EXPECT_EQ(mappings[1]->build_id.source, kBuildIdMissing);
}

TEST(PerfDataHandlerTest, LostSampleEventsAreHandledInNewerPerf) {
  for (auto perf_version :
       {"7.0.93.934.asdfa.avava", "6.1.456", "6.123-google"}) {
    quipper::PerfDataProto proto;

    // File attrs are required for sample event processing.
    auto* file_attr = proto.add_file_attrs();
    file_attr->add_ids(1);
    file_attr->add_ids(2);
    proto.add_file_attrs();

    // Set the perf_version to a version that supports counting lost samples
    // from lost_samples_event.
    proto.mutable_string_metadata()->mutable_perf_version()->set_value(
        perf_version);

    // Add a lost_samples_event.
    auto* lost_samples_event = proto.add_events()->mutable_lost_samples_event();
    lost_samples_event->mutable_sample_info()->set_id(1);
    lost_samples_event->mutable_sample_info()->set_pid(100);
    lost_samples_event->mutable_sample_info()->set_tid(100);
    lost_samples_event->set_num_lost(5);

    // Add a lost_event, which should not be handled in perf data with newer
    // version.
    auto* lost_event = proto.add_events()->mutable_lost_event();
    lost_event->mutable_sample_info()->set_id(2);
    lost_event->mutable_sample_info()->set_pid(100);
    lost_event->mutable_sample_info()->set_tid(100);
    lost_event->set_lost(10);

    // Add a lost_samples_event, which should not be handled if the sample ID is
    // not in the corresponding file attribute.
    auto* lost_samples_event2 =
        proto.add_events()->mutable_lost_samples_event();
    lost_samples_event2->mutable_sample_info()->set_id(3);
    lost_samples_event2->mutable_sample_info()->set_pid(100);
    lost_samples_event2->mutable_sample_info()->set_tid(100);
    lost_samples_event2->set_num_lost(3);

    TestPerfDataHandler handler({},
                                std::unordered_map<std::string, std::string>{});
    PerfDataHandler::Process(proto, &handler);

    EXPECT_EQ(handler.SeenAddrMappings().size(), 5)
        << " perf_version:" << perf_version;
  }
}

TEST(PerfDataHandlerTest, LostEventsAreHandledInOlderPerf) {
  for (auto perf_version : {"6.0.456", "random-string", ""}) {
    quipper::PerfDataProto proto;

    // File attrs are required for sample event processing.
    auto* file_attr = proto.add_file_attrs();
    file_attr->add_ids(1);
    file_attr->add_ids(2);

    // Set the perf_version to a version that supports counting lost samples
    // from lost_samples_event.
    proto.mutable_string_metadata()->mutable_perf_version()->set_value(
        perf_version);

    // Add a lost_samples_event, which should not be handled in perf data with
    // older version
    auto* lost_samples_event = proto.add_events()->mutable_lost_samples_event();
    lost_samples_event->mutable_sample_info()->set_id(1);
    lost_samples_event->mutable_sample_info()->set_pid(100);
    lost_samples_event->mutable_sample_info()->set_tid(100);
    lost_samples_event->set_num_lost(5);

    // Add a lost_event, which should be handled in perf data with older
    // version.
    auto* lost_event = proto.add_events()->mutable_lost_event();
    lost_event->mutable_sample_info()->set_id(2);
    lost_event->mutable_sample_info()->set_pid(100);
    lost_event->mutable_sample_info()->set_tid(100);
    lost_event->set_lost(10);

    TestPerfDataHandler handler({},
                                std::unordered_map<std::string, std::string>{});
    PerfDataHandler::Process(proto, &handler);

    EXPECT_EQ(handler.SeenAddrMappings().size(), 10)
        << " perf_version: " << perf_version;
  }
}

TEST(PerfDataHandlerTest, SpeAuxtraceIntoSamples) {
  quipper::PerfDataProto proto;

  // File attrs are required for sample event processing.
  uint64_t file_attr_id = 0;
  auto* file_attr = proto.add_file_attrs();
  file_attr->add_ids(file_attr_id);

  // Add a fork and a comm events for tid->pid mapping .
  auto* fork = proto.add_events()->mutable_fork_event();
  fork->set_tid(0x5f80);
  fork->set_pid(0x1);
  auto* comm = proto.add_events()->mutable_comm_event();
  comm->set_tid(0xe);
  comm->set_pid(2);

  // Add an auxtrace info event.
  proto.add_events()->mutable_auxtrace_info_event()->set_type(
      quipper::PERF_AUXTRACE_ARM_SPE);

  // Add an auxtrace event.
  auto* auxtrace_event = proto.add_events()->mutable_auxtrace_event();
  std::string trace_data = quipper::GenerateBinaryTrace({
      ///////////////////////////////// record 0
      "b0 d0 c2 a1 ed 66 ba ff c0",  // PC 0xffba66eda1c2d0 el2 ns=1
      "00 00 00 00 00",              // PAD
      "65 80 5f 00 00",              // CONTEXT 0x5f80 el2
      "49 00",                       // LD GP-REG
      "52 16 00",                    // EV RETIRED L1D-ACCESS TLB-ACCESS
      "99 04 00",                    // LAT 4 ISSUE
      "98 0c 00",                    // LAT 12 TOT
      "b2 28 6b 09 03 37 0e ff 00",  // VA 0xff0e3703096b28
      "9a 01 00",                    // LAT 1 XLAT
      "00 00 00 00 00 00 00 00 00",  // PAD
      "43 00",                       // DATA-SOURCE 0
      "00 00",                       // PAD
      "71 2e 65 2f 6a 0a 00 00 00",  // TS 44731163950
      ///////////////////////////////// record 1
      "b0 e0 b0 ef ed 66 ba ff c0",  // PC 0xffba66edefb0e0 el2 ns=1
      "00 00 00 00 00",              // PAD
      "65 0e 00 00 00",              // CONTEXT 0xe el2
      "4a 01",                       // B COND
      "52 42 00",                    // EV RETIRED NOT-TAKEN
      "99 10 00",                    // LAT 16 ISSUE
      "98 11 00",                    // LAT 17 TOT
      "b1 e4 b0 ef ed 66 ba ff c0",  // TGT 0xffba66edefb0e4 el2 ns=1
      "00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00",  // PAD
      "71 8d 65 2f 6a 0a 00 00 00",                       // TS 44731164045
  });
  auxtrace_event->set_trace_data(trace_data);

  // There record 1 sample is a branch sample, so expecting one branch stack
  // entry.
  std::vector<BranchStackEntry> expected_br_entries;
  BranchStackEntry br;
  br.set_from_ip(0xffffba66edefb0e0);
  br.set_to_ip(0xffffba66edefb0e4);
  expected_br_entries.push_back(br);

  TestPerfDataHandler handler({{}, expected_br_entries},
                              std::unordered_map<std::string, std::string>{});
  PerfDataHandler::Process(proto, &handler);

  const auto& sample_events = handler.SeenSampleEvents();
  ASSERT_EQ(sample_events.size(), 2);
  // Match to the correct pids.
  EXPECT_EQ(sample_events[0].pid(), 1);
  EXPECT_EQ(sample_events[1].pid(), 2);

  const auto& spe_records = handler.SeenArmSpeRecords();
  ASSERT_EQ(spe_records.size(), 2);
  EXPECT_EQ(spe_records[0].total_lat, 12);
  EXPECT_EQ(spe_records[0].issue_lat, 4);
  EXPECT_EQ(spe_records[0].translation_lat, 1);
  EXPECT_EQ(spe_records[1].total_lat, 17);
  EXPECT_EQ(spe_records[1].issue_lat, 16);
}

TEST(PerfDataHandlerTest, KsymbolIntoMappings) {
  quipper::PerfDataProto proto;
  std::string mock_filename = "bpf_prog_bec4c5629f7c7e2d_netcg_bind4";

  // File attrs are required for sample event processing.
  uint64_t file_attr_id = 0;
  auto* file_attr = proto.add_file_attrs();
  file_attr->add_ids(file_attr_id);

  // Add a ksymbol event.
  auto* ksymbol_event = proto.add_events()->mutable_ksymbol_event();
  ksymbol_event->set_addr(0x1000);
  ksymbol_event->set_len(0x500);
  ksymbol_event->set_ksym_type(quipper::PERF_RECORD_KSYMBOL_TYPE_BPF);
  ksymbol_event->set_flags(0);
  ksymbol_event->set_name(mock_filename);

  std::unordered_map<std::string, std::string> expected_filename_to_build_id;
  expected_filename_to_build_id[mock_filename] = "";
  TestPerfDataHandler handler({}, expected_filename_to_build_id);
  PerfDataHandler::Process(proto, &handler);
  handler.CheckSeenFilenames();
}

namespace {

void AddMMapEvent(quipper::PerfDataProto* proto, const std::string& filename,
                  uint64_t start, uint64_t len, uint64_t pgoff = 0,
                  uint32_t pid = 100) {
  auto* mmap = proto->add_events()->mutable_mmap_event();
  mmap->set_filename(filename);
  mmap->set_pid(pid);
  mmap->set_tid(pid);
  mmap->set_start(start);
  mmap->set_len(len);
  mmap->set_pgoff(pgoff);
}

void AddForkEvent(quipper::PerfDataProto* proto, uint32_t ppid, uint32_t pid) {
  auto* fork_event = proto->add_events()->mutable_fork_event();
  fork_event->set_ppid(ppid);
  fork_event->set_ptid(ppid);
  fork_event->set_pid(pid);
  fork_event->set_tid(pid);
}

void AddSampleEvent(quipper::PerfDataProto* proto, uint64_t addr,
                    uint32_t pid = 100) {
  auto* sample = proto->add_events()->mutable_sample_event();
  sample->set_pid(pid);
  sample->set_tid(pid);
  sample->set_addr(addr);
}

void AddCommEvent(quipper::PerfDataProto* proto, uint32_t pid,
                  const std::string& comm, bool is_exec) {
  auto* event = proto->add_events();
  if (is_exec) {
    event->mutable_header()->set_misc(quipper::PERF_RECORD_MISC_COMM_EXEC);
  }
  auto* comm_event = event->mutable_comm_event();
  comm_event->set_pid(pid);
  comm_event->set_tid(pid);
  comm_event->set_comm(comm);
}

}  // namespace

TEST(PerfDataHandlerTest, IgnoresMMapEventWithOverflowingRange) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  // 0xfffffffffffff000 + 0x2000 overflows uint64_t and wraps around to 0x1000.
  AddMMapEvent(&proto, "/bin/overflow", 0xfffffffffffff000ULL, 0x2000);
  AddMMapEvent(&proto, "/bin/valid", 0x1000, 0x1000);
  AddSampleEvent(&proto, 0x1100);
  AddSampleEvent(&proto, 0xfffffffffffff100ULL);

  TestPerfDataHandler handler({}, {{"/bin/valid", ""}});
  PerfDataHandler::Process(proto, &handler);

  handler.CheckSeenFilenames();
  EXPECT_EQ(0u, handler.SeenMMapFilenames().count("/bin/overflow"));
  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(2u, mappings.size());
  ASSERT_NE(nullptr, mappings[0]);
  EXPECT_EQ("/bin/valid", mappings[0]->filename);
  EXPECT_EQ(nullptr, mappings[1]);
}

TEST(PerfDataHandlerTest, IgnoresKernelPgoffFixupWithInvertedRange) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  // limit = 0x7fffffffffffe000 + 0x4000 = 0x8000000000002000 (> 2^63);
  // pgoff > 2^63 triggers start fix-up to 0xfffffffffffff000 >= limit.
  AddMMapEvent(&proto, "[kernel.kallsyms]", 0x7fffffffffffe000ULL, 0x4000,
               0xfffffffffffff000ULL);
  AddMMapEvent(&proto, "/bin/valid", 0x1000, 0x1000);
  AddSampleEvent(&proto, 0x1100);
  AddSampleEvent(&proto, 0xfffffffffffff100ULL);

  TestPerfDataHandler handler({}, {{"/bin/valid", ""}});
  PerfDataHandler::Process(proto, &handler);

  handler.CheckSeenFilenames();
  EXPECT_EQ(0u, handler.SeenMMapFilenames().count("[kernel.kallsyms]"));
  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(2u, mappings.size());
  ASSERT_NE(nullptr, mappings[0]);
  EXPECT_EQ("/bin/valid", mappings[0]->filename);
  EXPECT_EQ(nullptr, mappings[1]);
}

TEST(PerfDataHandlerTest, AppliesValidKernelPgoffFixup) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  // Page-aligning pgoff sets start = 0xffffffff81000000 (< limit).
  AddMMapEvent(&proto, "[kernel.kallsyms]", 0, 0xffffffff81001000ULL,
               0xffffffff81000123ULL);
  AddSampleEvent(&proto, 0x1000);
  AddSampleEvent(&proto, 0xffffffff81000100ULL);

  TestPerfDataHandler handler({}, {{"[kernel.kallsyms]", ""}});
  PerfDataHandler::Process(proto, &handler);

  handler.CheckSeenFilenames();
  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(2u, mappings.size());
  EXPECT_EQ(nullptr, mappings[0]);
  ASSERT_NE(nullptr, mappings[1]);
  EXPECT_EQ("[kernel.kallsyms]", mappings[1]->filename);
  EXPECT_EQ(0xffffffff81000000ULL, mappings[1]->start);
  EXPECT_EQ(0xffffffff81001000ULL, mappings[1]->limit);
}

namespace {

class CountingLostHandler : public PerfDataHandler {
 public:
  bool Sample(const SampleContext& sample) override {
    ++samples_;
    if (sample.lost) {
      ++lost_samples_;
    }
    return true;
  }
  void Comm(const CommContext& comm) override {}
  void MMap(const MMapContext& mmap) override {}

  uint64_t samples() const { return samples_; }
  uint64_t lost_samples() const { return lost_samples_; }

 private:
  uint64_t samples_ = 0;
  uint64_t lost_samples_ = 0;
};

}  // namespace

TEST(PerfDataHandlerTest, ClampsExcessiveLostEventCount) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(1);

  auto* lost_event = proto.add_events()->mutable_lost_event();
  lost_event->set_id(1);
  lost_event->mutable_sample_info()->set_pid(100);
  lost_event->mutable_sample_info()->set_tid(100);
  lost_event->set_lost(1ULL << 62);

  CountingLostHandler handler;
  PerfDataHandler::Process(proto, &handler);

  EXPECT_EQ(handler.samples(), 1048576);
  EXPECT_EQ(handler.lost_samples(), 1048576);
}

TEST(PerfDataHandlerTest, CapsLostSamplesAcrossMultipleEvents) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(1);
  proto.add_file_attrs();
  proto.mutable_string_metadata()->mutable_perf_version()->set_value("6.1.0");

  auto* unknown = proto.add_events()->mutable_lost_samples_event();
  unknown->mutable_sample_info()->set_id(99);
  unknown->mutable_sample_info()->set_pid(100);
  unknown->mutable_sample_info()->set_tid(100);
  unknown->set_num_lost(std::numeric_limits<uint64_t>::max());

  for (int i = 0; i < 2; ++i) {
    auto* ev = proto.add_events()->mutable_lost_samples_event();
    ev->mutable_sample_info()->set_id(1);
    ev->mutable_sample_info()->set_pid(100);
    ev->mutable_sample_info()->set_tid(100);
    ev->set_num_lost(1ULL << 20);
  }

  CountingLostHandler handler;
  PerfDataHandler::Process(proto, &handler);

  EXPECT_EQ(handler.samples(), 1048576);
  EXPECT_EQ(handler.lost_samples(), 1048576);
}

TEST(PerfDataHandlerTest, ForkInheritsParentMappingsAndIsolatesCowMutations) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  // Parent maps region A and forks child.
  AddMMapEvent(&proto, "/lib/a.so", /*start=*/0x1000, /*len=*/0x1000,
               /*pgoff=*/0, /*pid=*/100);
  AddForkEvent(&proto, /*ppid=*/100, /*pid=*/200);
  // Sample 0: child sees inherited region A before any mutation.
  AddSampleEvent(&proto, /*addr=*/0x1100, /*pid=*/200);

  // Child overwrites region A with B; parent adds region C.
  AddMMapEvent(&proto, "/lib/b.so", /*start=*/0x1000, /*len=*/0x1000,
               /*pgoff=*/0, /*pid=*/200);
  AddMMapEvent(&proto, "/lib/c.so", /*start=*/0x3000, /*len=*/0x1000,
               /*pgoff=*/0, /*pid=*/100);

  // Samples 1..2: child sees B at 0x1100 and nothing at parent's C (0x3100).
  AddSampleEvent(&proto, /*addr=*/0x1100, /*pid=*/200);
  AddSampleEvent(&proto, /*addr=*/0x3100, /*pid=*/200);
  // Samples 3..4: parent still sees original A at 0x1100 and C at 0x3100.
  AddSampleEvent(&proto, /*addr=*/0x1100, /*pid=*/100);
  AddSampleEvent(&proto, /*addr=*/0x3100, /*pid=*/100);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::Process(proto, &handler);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 5);
  ASSERT_NE(mappings[0], nullptr);
  EXPECT_EQ(mappings[0]->filename, "/lib/a.so");
  ASSERT_NE(mappings[1], nullptr);
  EXPECT_EQ(mappings[1]->filename, "/lib/b.so");
  EXPECT_EQ(mappings[2], nullptr);
  ASSERT_NE(mappings[3], nullptr);
  EXPECT_EQ(mappings[3]->filename, "/lib/a.so");
  ASSERT_NE(mappings[4], nullptr);
  EXPECT_EQ(mappings[4]->filename, "/lib/c.so");
}

TEST(PerfDataHandlerTest,
     ManyForkEventsShareParentMappingsWithoutQuadraticCopy) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr int kNumMappings = 10000;
  constexpr int kNumForks = 10000;
  constexpr uint32_t kParentPid = 100;
  constexpr uint64_t kPageSize = 0x1000;
  for (int i = 0; i < kNumMappings; ++i) {
    AddMMapEvent(&proto, "/lib/m" + std::to_string(i),
                 static_cast<uint64_t>(i) * kPageSize, kPageSize,
                 /*pgoff=*/0, kParentPid);
  }
  for (int i = 0; i < kNumForks; ++i) {
    AddForkEvent(&proto, kParentPid, kParentPid + 1 + i);
  }
  // Last child pid is 100 + 1 + 9999 = 10100; sample mapping 5000.
  constexpr uint32_t kLastChildPid = kParentPid + kNumForks;
  constexpr uint64_t kTargetIndex = 5000;
  AddSampleEvent(&proto, kTargetIndex * kPageSize + 0x100, kLastChildPid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::Process(proto, &handler);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 1);
  ASSERT_NE(mappings[0], nullptr);
  // 5000 * 0x1000 = 0x1388000; 5001 * 0x1000 = 0x1389000.
  EXPECT_EQ(mappings[0]->filename, "/lib/m5000");
  EXPECT_EQ(mappings[0]->start, kTargetIndex * kPageSize);
  EXPECT_EQ(mappings[0]->limit, (kTargetIndex + 1) * kPageSize);
}

TEST(PerfDataHandlerTest, ForkMMapCloneBudgetCapsRepeatedCowClones) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr uint32_t kParentPid = 100;
  constexpr uint32_t kUnmutatedChildPid = 101;
  constexpr int kParentMappings = 64;
  constexpr uint64_t kPageSize = 0x1000;
  for (int i = 1; i <= kParentMappings; ++i) {
    AddMMapEvent(&proto, "/lib/parent.so", static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, kParentPid);
  }
  AddForkEvent(&proto, kParentPid, kUnmutatedChildPid);

  constexpr int kMutatingChildren = 20;
  constexpr uint32_t kChildBasePid = 200;
  constexpr uint64_t kChildAddrBase = 0x10000000;
  for (int i = 0; i < kMutatingChildren; ++i) {
    const uint32_t child_pid = kChildBasePid + i;
    AddForkEvent(&proto, kParentPid, child_pid);
    AddMMapEvent(&proto, "/lib/child_" + std::to_string(i),
                 kChildAddrBase + static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, child_pid);
  }

  // Budget is 1,024 live cloned entries. First 16 children clone
  // 16 * 64 = 1,024 <= 1,024 entries (pid 200 is i=0, pid 215 is i=15).
  constexpr uint64_t kParentSampleAddr = 0x1100;
  AddSampleEvent(&proto, kParentSampleAddr, /*pid=*/200);
  AddSampleEvent(&proto, kChildAddrBase + 0x100, /*pid=*/200);
  AddSampleEvent(&proto, kParentSampleAddr, /*pid=*/215);

  // Child 216 (i=16) would reach 17 * 64 = 1,088 > 1,024, so it drops
  // inherited parent mappings and keeps only its own new mapping.
  constexpr int kOverBudgetIndex = 16;
  constexpr uint32_t kOverBudgetPid = kChildBasePid + kOverBudgetIndex;
  AddSampleEvent(&proto, kParentSampleAddr, kOverBudgetPid);
  AddSampleEvent(&proto, kChildAddrBase + kOverBudgetIndex * kPageSize + 0x100,
                 kOverBudgetPid);

  // Unmutated sibling (pid=101) and parent (pid=100) keep shared mappings.
  AddSampleEvent(&proto, kParentSampleAddr, kUnmutatedChildPid);
  AddSampleEvent(&proto, kParentSampleAddr, kParentPid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::ProcessOptions options;
  options.max_cloned_mmap_entries = 1024;
  PerfDataHandler::Process(proto, &handler, options);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 7);
  // Child 200 (within budget): inherited parent + own new mapping.
  ASSERT_NE(mappings[0], nullptr);
  EXPECT_EQ(mappings[0]->filename, "/lib/parent.so");
  ASSERT_NE(mappings[1], nullptr);
  EXPECT_EQ(mappings[1]->filename, "/lib/child_0");
  // Child 215 (last within budget): inherited parent mapping intact.
  ASSERT_NE(mappings[2], nullptr);
  EXPECT_EQ(mappings[2]->filename, "/lib/parent.so");
  // Child 216 (over budget): dropped parent mapping, kept own new mapping.
  EXPECT_EQ(mappings[3], nullptr);
  ASSERT_NE(mappings[4], nullptr);
  EXPECT_EQ(mappings[4]->filename, "/lib/child_16");
  // Unmutated sibling and parent remain intact.
  ASSERT_NE(mappings[5], nullptr);
  EXPECT_EQ(mappings[5]->filename, "/lib/parent.so");
  ASSERT_NE(mappings[6], nullptr);
  EXPECT_EQ(mappings[6]->filename, "/lib/parent.so");
}

TEST(PerfDataHandlerTest,
     BogusMMapEventsOnForkedChildPreserveSharedMappingsAndCowBudget) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr uint32_t kParentPid = 100;
  constexpr uint32_t kBogusChildPid = 101;
  constexpr uint32_t kPostExhaustionChildPid = 1000;
  constexpr int kParentMappings = 64;
  constexpr uint64_t kPageSize = 0x1000;
  for (int i = 1; i <= kParentMappings; ++i) {
    AddMMapEvent(&proto, "/lib/parent.so", static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, kParentPid);
  }

  // Bogus MMapEvents (len == 0, start + len overflow, and inverted kernel
  // pgoff fix-up) on a forked child must return before CoW cloning.
  AddForkEvent(&proto, kParentPid, kBogusChildPid);
  AddMMapEvent(&proto, "/lib/zero_len", 0x10000000, /*len=*/0, /*pgoff=*/0,
               kBogusChildPid);
  AddMMapEvent(&proto, "/lib/overflow", 0xfffffffffffff000ULL, 0x2000,
               /*pgoff=*/0, kBogusChildPid);
  AddMMapEvent(&proto, "[kernel.kallsyms]", 0x7fffffffffffe000ULL, 0x4000,
               0xfffffffffffff000ULL, kBogusChildPid);

  // 16 mutating children clone 16 * 64 = 1,024 <= 1,024 entries. If
  // kBogusChildPid had cloned 64 entries, child 16 (pid 215) would reach
  // 17 * 64 = 1,088 > 1,024 and lose parent mappings. Child 17 (pid 216)
  // reaches 17 * 64 = 1,088 > 1,024 and exhausts the budget.
  constexpr int kMutatingChildren = 17;
  constexpr uint32_t kChildBasePid = 200;
  constexpr uint64_t kChildAddrBase = 0x10000000;
  for (int i = 0; i < kMutatingChildren; ++i) {
    const uint32_t child_pid = kChildBasePid + i;
    AddForkEvent(&proto, kParentPid, child_pid);
    AddMMapEvent(&proto, "/lib/child_" + std::to_string(i),
                 kChildAddrBase + static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, child_pid);
  }

  // After budget exhaustion, an inverted kernel pgoff MMapEvent on a forked
  // child must still preserve its inherited parent mappings.
  AddForkEvent(&proto, kParentPid, kPostExhaustionChildPid);
  AddMMapEvent(&proto, "[kernel.kallsyms]", 0x7fffffffffffe000ULL, 0x4000,
               0xfffffffffffff000ULL, kPostExhaustionChildPid);

  constexpr uint64_t kParentSampleAddr = 0x1100;
  AddSampleEvent(&proto, kParentSampleAddr, kBogusChildPid);
  AddSampleEvent(&proto, kParentSampleAddr, /*pid=*/215);
  AddSampleEvent(&proto, kParentSampleAddr, /*pid=*/216);
  AddSampleEvent(&proto, kParentSampleAddr, kPostExhaustionChildPid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::ProcessOptions options;
  options.max_cloned_mmap_entries = 1024;
  PerfDataHandler::Process(proto, &handler, options);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 4);
  ASSERT_NE(mappings[0], nullptr);
  EXPECT_EQ(mappings[0]->filename, "/lib/parent.so");
  ASSERT_NE(mappings[1], nullptr);
  EXPECT_EQ(mappings[1]->filename, "/lib/parent.so");
  EXPECT_EQ(mappings[2], nullptr);
  ASSERT_NE(mappings[3], nullptr);
  EXPECT_EQ(mappings[3]->filename, "/lib/parent.so");
}

TEST(PerfDataHandlerTest,
     ParentKeepsMappingsOnPostForkMMapAfterCloneBudgetExhausted) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr uint32_t kParentPid = 100;
  constexpr uint32_t kLateChildPid = 800;
  constexpr int kParentMappings = 64;
  constexpr uint64_t kPageSize = 0x1000;
  for (int i = 1; i <= kParentMappings; ++i) {
    AddMMapEvent(&proto, "/lib/parent.so", static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, kParentPid);
  }

  // 16 mutating children consume 16 * 64 = 1,024 == 1,024 live entries,
  // leaving 0 clone budget remaining.
  constexpr int kMutatingChildren = 16;
  constexpr uint32_t kChildBasePid = 200;
  constexpr uint64_t kChildAddrBase = 0x10000000;
  for (int i = 0; i < kMutatingChildren; ++i) {
    const uint32_t child_pid = kChildBasePid + i;
    AddForkEvent(&proto, kParentPid, child_pid);
    AddMMapEvent(&proto, "/lib/child_" + std::to_string(i),
                 kChildAddrBase + static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, child_pid);
  }

  // Parent forks kLateChildPid while budget is exhausted (use_count() == 2).
  AddForkEvent(&proto, kParentPid, kLateChildPid);
  constexpr uint64_t kParentSampleAddr = 0x1100;
  AddSampleEvent(&proto, kParentSampleAddr, kLateChildPid);

  // Parent maps an extra library after fork; moving the shared TrackedMMap
  // preserves the parent's pre-fork mappings in O(1) while emptying the
  // shared map for kLateChildPid (and without leaking the new mapping).
  constexpr uint64_t kParentExtraAddr = 0x20000000;
  AddMMapEvent(&proto, "/lib/parent_extra.so", kParentExtraAddr, kPageSize,
               /*pgoff=*/0, kParentPid);
  AddSampleEvent(&proto, kParentSampleAddr, kParentPid);
  AddSampleEvent(&proto, kParentExtraAddr + 0x100, kParentPid);
  AddSampleEvent(&proto, kParentSampleAddr, kLateChildPid);
  AddSampleEvent(&proto, kParentExtraAddr + 0x100, kLateChildPid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::ProcessOptions options;
  options.max_cloned_mmap_entries = 1024;
  PerfDataHandler::Process(proto, &handler, options);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 5);
  ASSERT_NE(mappings[0], nullptr);
  EXPECT_EQ(mappings[0]->filename, "/lib/parent.so");
  ASSERT_NE(mappings[1], nullptr);
  EXPECT_EQ(mappings[1]->filename, "/lib/parent.so");
  ASSERT_NE(mappings[2], nullptr);
  EXPECT_EQ(mappings[2]->filename, "/lib/parent_extra.so");
  EXPECT_EQ(mappings[3], nullptr);
  EXPECT_EQ(mappings[4], nullptr);
}

TEST(PerfDataHandlerTest, NonExecCommEventPreservesInheritedForkMappings) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr uint32_t kParentPid = 100;
  constexpr uint32_t kChildPid = 200;
  AddMMapEvent(&proto, "/lib/parent.so", /*start=*/0x1000, /*len=*/0x1000,
               /*pgoff=*/0, kParentPid);
  AddForkEvent(&proto, kParentPid, kChildPid);
  // Setting thread name via prctl(PR_SET_NAME) without
  // PERF_RECORD_MISC_COMM_EXEC must preserve inherited parent mappings even
  // before any child mmap.
  AddCommEvent(&proto, kChildPid, "worker-thread", /*is_exec=*/false);
  AddSampleEvent(&proto, /*addr=*/0x1100, kChildPid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::Process(proto, &handler);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 1);
  ASSERT_NE(mappings[0], nullptr);
  EXPECT_EQ(mappings[0]->filename, "/lib/parent.so");
}

TEST(PerfDataHandlerTest,
     CommExecClearsInheritedMappingsAndReclaimsLiveCowBudget) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr uint32_t kParentPid = 100;
  constexpr uint32_t kNewChildPid = 800;
  constexpr int kParentMappings = 64;
  constexpr uint64_t kPageSize = 0x1000;
  for (int i = 1; i <= kParentMappings; ++i) {
    AddMMapEvent(&proto, "/lib/parent.so", static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, kParentPid);
  }

  // 16 mutating children consume 16 * 64 = 1,024 == 1,024 live cloned entries.
  constexpr int kMutatingChildren = 16;
  constexpr uint32_t kChildBasePid = 200;
  constexpr uint64_t kChildAddrBase = 0x10000000;
  for (int i = 0; i < kMutatingChildren; ++i) {
    const uint32_t child_pid = kChildBasePid + i;
    AddForkEvent(&proto, kParentPid, child_pid);
    AddMMapEvent(&proto, "/lib/pre_exec",
                 kChildAddrBase + static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, child_pid);
  }

  // Child 200 execs, clearing its pre-exec map and returning 64 live cloned
  // entries to the budget.
  constexpr uint64_t kNewBinAddr = 0x400000;
  AddCommEvent(&proto, /*pid=*/200, "new_bin", /*is_exec=*/true);
  AddMMapEvent(&proto, "/bin/new_bin", kNewBinAddr, kPageSize, /*pgoff=*/0,
               /*pid=*/200);

  // Forking and mutating kNewChildPid succeeds because 64 entries were
  // reclaimed when child 200 exec'd.
  AddForkEvent(&proto, kParentPid, kNewChildPid);
  AddMMapEvent(&proto, "/lib/child_800.so", /*start=*/0x20000000, kPageSize,
               /*pgoff=*/0, kNewChildPid);

  constexpr uint64_t kParentSampleAddr = 0x1100;
  AddSampleEvent(&proto, kParentSampleAddr, /*pid=*/200);
  AddSampleEvent(&proto, kChildAddrBase + 0x100, /*pid=*/200);
  AddSampleEvent(&proto, kNewBinAddr + 0x100, /*pid=*/200);
  AddSampleEvent(&proto, kParentSampleAddr, kNewChildPid);
  AddSampleEvent(&proto, kParentSampleAddr, kParentPid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::ProcessOptions options;
  options.max_cloned_mmap_entries = 1024;
  PerfDataHandler::Process(proto, &handler, options);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 5);
  EXPECT_EQ(mappings[0], nullptr);
  EXPECT_EQ(mappings[1], nullptr);
  ASSERT_NE(mappings[2], nullptr);
  EXPECT_EQ(mappings[2]->filename, "/bin/new_bin");
  ASSERT_NE(mappings[3], nullptr);
  EXPECT_EQ(mappings[3]->filename, "/lib/parent.so");
  ASSERT_NE(mappings[4], nullptr);
  EXPECT_EQ(mappings[4]->filename, "/lib/parent.so");
}

TEST(PerfDataHandlerTest,
     ParentCommExecPreservesInheritedMappingsInUnmutatedChildren) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr uint32_t kParentPid = 100;
  constexpr uint32_t kChild1Pid = 200;
  constexpr uint32_t kChild2Pid = 201;
  AddMMapEvent(&proto, "/lib/parent_pre_exec.so", /*start=*/0x1000,
               /*len=*/0x1000, /*pgoff=*/0, kParentPid);
  AddForkEvent(&proto, kParentPid, kChild1Pid);
  AddForkEvent(&proto, kParentPid, kChild2Pid);

  // Parent execs and replaces its own address space; unmutated children keep
  // their inherited pre-exec mappings via shared_ptr.
  AddCommEvent(&proto, kParentPid, "new_parent", /*is_exec=*/true);
  AddMMapEvent(&proto, "/bin/new_parent", /*start=*/0x400000, /*len=*/0x1000,
               /*pgoff=*/0, kParentPid);

  AddSampleEvent(&proto, /*addr=*/0x1100, kParentPid);
  AddSampleEvent(&proto, /*addr=*/0x400100, kParentPid);
  AddSampleEvent(&proto, /*addr=*/0x1100, kChild1Pid);
  AddSampleEvent(&proto, /*addr=*/0x1100, kChild2Pid);
  AddSampleEvent(&proto, /*addr=*/0x400100, kChild1Pid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::Process(proto, &handler);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 5);
  EXPECT_EQ(mappings[0], nullptr);
  ASSERT_NE(mappings[1], nullptr);
  EXPECT_EQ(mappings[1]->filename, "/bin/new_parent");
  ASSERT_NE(mappings[2], nullptr);
  EXPECT_EQ(mappings[2]->filename, "/lib/parent_pre_exec.so");
  ASSERT_NE(mappings[3], nullptr);
  EXPECT_EQ(mappings[3]->filename, "/lib/parent_pre_exec.so");
  EXPECT_EQ(mappings[4], nullptr);
}

TEST(PerfDataHandlerTest,
     RepeatedSameChildForkAndMMapBoundedByTotalCloneBudget) {
  quipper::PerfDataProto proto;
  proto.add_file_attrs()->add_ids(0);

  constexpr uint32_t kParentPid = 100;
  constexpr uint32_t kReusedChildPid = 200;
  constexpr int kParentMappings = 64;
  constexpr uint64_t kPageSize = 0x1000;
  for (int i = 1; i <= kParentMappings; ++i) {
    AddMMapEvent(&proto, "/lib/parent.so", static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, kParentPid);
  }

  // Budget is 1,024 cumulative cloned entries (live budget stays at default
  // 1ULL << 25). Repeating ForkEvent + MMapEvent on kReusedChildPid frees the
  // prior clone at each ForkEvent so live cloned entries stay <= 64, while
  // cumulative clones hit 16 * 64 = 1,024 <= 1,024 on iteration 15 and
  // 17 * 64 = 1,088 > 1,024 on iteration 16.
  constexpr int kIterations = 17;
  constexpr uint64_t kChildAddrBase = 0x10000000;
  constexpr uint64_t kParentSampleAddr = 0x1100;
  for (int i = 0; i < kIterations; ++i) {
    AddForkEvent(&proto, kParentPid, kReusedChildPid);
    AddMMapEvent(&proto, "/lib/iter_" + std::to_string(i),
                 kChildAddrBase + static_cast<uint64_t>(i) * kPageSize,
                 kPageSize, /*pgoff=*/0, kReusedChildPid);
    if (i == 15) {
      AddSampleEvent(&proto, kParentSampleAddr, kReusedChildPid);
      AddSampleEvent(&proto, kChildAddrBase + 15 * kPageSize + 0x100,
                     kReusedChildPid);
    }
  }
  AddSampleEvent(&proto, kParentSampleAddr, kReusedChildPid);
  AddSampleEvent(&proto, kChildAddrBase + 16 * kPageSize + 0x100,
                 kReusedChildPid);
  AddSampleEvent(&proto, kParentSampleAddr, kParentPid);

  TestPerfDataHandler handler({}, {});
  PerfDataHandler::ProcessOptions options;
  options.max_total_cloned_mmap_entries = 1024;
  PerfDataHandler::Process(proto, &handler, options);

  const auto& mappings = handler.SeenAddrMappings();
  ASSERT_EQ(mappings.size(), 5);
  // Iteration 15 (16th clone, 16 * 64 = 1,024 <= 1,024): inherited parent +
  // child mapping both resolve.
  ASSERT_NE(mappings[0], nullptr);
  EXPECT_EQ(mappings[0]->filename, "/lib/parent.so");
  ASSERT_NE(mappings[1], nullptr);
  EXPECT_EQ(mappings[1]->filename, "/lib/iter_15");
  // Iteration 16 (17th clone, 17 * 64 = 1,088 > 1,024): parent mapping dropped
  // even though live cloned entries are 0; child's own new mapping and
  // parent's map remain intact.
  EXPECT_EQ(mappings[2], nullptr);
  ASSERT_NE(mappings[3], nullptr);
  EXPECT_EQ(mappings[3]->filename, "/lib/iter_16");
  ASSERT_NE(mappings[4], nullptr);
  EXPECT_EQ(mappings[4]->filename, "/lib/parent.so");
}
}  // namespace perftools

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
