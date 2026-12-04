// Copyright (c) 2012 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "perf_recorder.h"

#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "base/logging.h"
#include "compat/proto.h"
#include "perf_option_parser.h"
#include "perf_parser.h"
#include "perf_protobuf_io.h"
#include "run_command.h"
#include "scoped_temp_path.h"

namespace quipper {

namespace {

// Reads a perf data file and converts it to a PerfDataProto, which is stored as
// a serialized string in |output_string|. Returns true on success.
bool ParsePerfDataFileToString(const std::string& filename,
                               std::string* output_string) {
  // Now convert it into a protobuf.

  PerfParserOptions options;
  // Make sure to remap address for security reasons.
  options.do_remap = true;
  // Discard unused perf events to reduce the protobuf size.
  options.discard_unused_events = true;
  // Read buildids from the filesystem ourself.
  options.read_missing_buildids = true;
  // Resolve split huge pages mappings.
  options.deduce_huge_page_mappings = true;

  PerfDataProto perf_data;
  return SerializeFromFileWithOptions(filename, options, &perf_data) &&
         perf_data.SerializeToString(output_string);
}

}  // namespace

PerfRecorder::PerfRecorder() : PerfRecorder({"/usr/bin/perf"}) {}

PerfRecorder::PerfRecorder(const std::vector<std::string>& perf_binary_command)
    : perf_binary_command_(perf_binary_command) {}

// Assemble the full command line:
// - Replace "perf" with |perf_binary_command_| to guarantee we run a binary
//   we trust.
// - Place quipper's own trusted flags before canonicalized caller options.
std::vector<std::string> PerfRecorder::FullPerfCommand(
    const ParsedPerfCommand& parsed, const double time_sec,
    const ScopedTempFile& output_file,
    const ScopedTempFile* inject_input_file) {
  std::vector<std::string> full_perf_args(perf_binary_command_);
  full_perf_args.emplace_back(PerfSubcommandName(parsed.subcommand));
  full_perf_args.emplace_back("-o");
  full_perf_args.emplace_back(output_file.path());

  if (parsed.subcommand == PerfSubcommand::kInject) {
    // We use sudo for all commands and perf inject may complain about the input
    // file not being owned by current user or root.
    full_perf_args.emplace_back("-f");
    if (inject_input_file != nullptr) {
      full_perf_args.emplace_back("-i");
      full_perf_args.emplace_back(inject_input_file->path());
    }
  }

  full_perf_args.insert(full_perf_args.end(), parsed.canonical_options.begin(),
                        parsed.canonical_options.end());

  if (parsed.subcommand != PerfSubcommand::kInject) {
    // Append the sleep command to run perf for |time_sec| seconds.
    std::stringstream time_string;
    time_string << time_sec;
    full_perf_args.insert(full_perf_args.end(),
                          {"--", "sleep", time_string.str()});
  }
  return full_perf_args;
}

bool PerfRecorder::RunCommandAndGetSerializedOutput(
    const std::vector<std::string>& perf_args, const double time_sec,
    const std::vector<std::string>& inject_args, std::string* output_string) {
  std::optional<ParsedPerfCommand> parsed = ParsePerfCommandLine(perf_args);
  if (!parsed.has_value()) {
    LOG(ERROR) << "Perf arguments are not safe to run";
    return false;
  }

  if (parsed->subcommand != PerfSubcommand::kRecord) {
    LOG(ERROR) << "Unsupported perf subcommand: "
               << PerfSubcommandName(parsed->subcommand);
    return false;
  }

  if (parsed->has_etm_event && inject_args.empty()) {
    LOG(ERROR) << "--inject_args must be provided when recording ETM";
    return false;
  }

  ScopedTempFile output_file;
  std::vector<std::string> full_perf_args =
      FullPerfCommand(*parsed, time_sec, output_file, nullptr);

  // The perf command writes the output to a file, so ignore stdout.
  int status = RunCommand(full_perf_args, nullptr);
  if (status != 0) {
    PLOG(ERROR) << "perf command failed with status: " << status << ", Error";
    return false;
  }

  if (inject_args.empty()) {
    return ParsePerfDataFileToString(output_file.path(), output_string);
  }

  // If provided, run perf inject on the previous output of perf.
  std::optional<ParsedPerfCommand> parsed_inject =
      ParsePerfCommandLine(inject_args);
  if (!parsed_inject.has_value()) {
    LOG(ERROR) << "Perf inject arguments are not safe to run";
    return false;
  }

  if (parsed_inject->subcommand != PerfSubcommand::kInject) {
    LOG(ERROR) << "Unsupported perf subcommand for perf inject: "
               << PerfSubcommandName(parsed_inject->subcommand);
    return false;
  }

  ScopedTempFile& inject_input = output_file;
  ScopedTempFile inject_output;
  std::vector<std::string> full_inject_args =
      FullPerfCommand(*parsed_inject, 0, inject_output, &inject_input);
  status = RunCommand(full_inject_args, nullptr);
  if (status != 0) {
    PLOG(ERROR) << "perf inject failed with status: " << status << ", Error";
    return false;
  }
  return ParsePerfDataFileToString(inject_output.path(), output_string);
}

}  // namespace quipper
