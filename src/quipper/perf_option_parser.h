// Copyright 2015 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROMIUMOS_WIDE_PROFILING_PERF_OPTION_PARSER_H_
#define CHROMIUMOS_WIDE_PROFILING_PERF_OPTION_PARSER_H_

#include <optional>
#include <string>
#include <vector>

namespace quipper {

// NOTE: This package intentionally avoids string manipulation libraries and
// rolls its own simplified versions because: (i) some of them are banned in
// ChromeOS; (ii) we want to avoid signed overflow / locale bugs & keep things
// trivial to fuzz.

// Allowlisted perf subcommands accepted by ParsePerfCommandLine.
enum class PerfSubcommand {
  kRecord,
  kInject,
};

// Returns the CLI token for |subcommand| ("record" or "inject").
const char* PerfSubcommandName(PerfSubcommand subcommand);

// Structured representation of a validated perf command line.
struct ParsedPerfCommand {
  PerfSubcommand subcommand = PerfSubcommand::kRecord;

  // Canonicalized option tokens ready to pass to perf after the subcommand and
  // quipper's own trusted flags. Value-taking options are always emitted in
  // attached "--long=value" form so Linux perf cannot shift argv boundaries,
  // and boolean options are emitted in "--long" form (except "-g" on perf
  // record, which has no long equivalent).
  std::vector<std::string> canonical_options;

  // True iff an allowlisted event option (-e / --event) specifies a cs_etm
  // event.
  bool has_etm_event = false;
};

// Parses and validates |args| against a strict allowlist of safe perf
// subcommands, options, and option-value grammars before quipper adds its own
// trusted flags (such as "-o /tmp/perf.data" and "-- sleep 2"). Requires
// args[0] == "perf". Returns a canonicalized ParsedPerfCommand iff the command
// line is safe.
std::optional<ParsedPerfCommand> ParsePerfCommandLine(
    const std::vector<std::string>& args);

// Convenience wrapper returning true iff ParsePerfCommandLine(args) succeeds.
bool ValidatePerfCommandLine(const std::vector<std::string>& args);

}  // namespace quipper

#endif  // CHROMIUMOS_WIDE_PROFILING_PERF_OPTION_PARSER_H_
