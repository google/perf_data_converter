// Copyright 2015 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#include "perf_option_parser.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace quipper {

namespace {

enum class OptionType {
  Boolean,                // Has no value.
  Value,                  // Requires --opt=val or --opt/-o <val>.
  OptionalAttachedValue,  // Optional attached value (--opt[=val]);
                          // never consumes the next argument.
};

using OptionMap = std::map<std::string_view, OptionType>;

// Option tables are restricted to the flags actively used by ChromeOS.
const OptionMap& GetPerfRecordOptions() {
  static const auto* kPerfRecordOptions = new OptionMap{
      {"-e", OptionType::Value},
      {"--event", OptionType::Value},
      {"-a", OptionType::Boolean},
      {"--all-cpus", OptionType::Boolean},
      {"-c", OptionType::Value},
      {"--count", OptionType::Value},
      {"-F", OptionType::Value},
      {"--freq", OptionType::Value},
      {"-g", OptionType::Boolean},
      {"-b", OptionType::Boolean},
      {"--branch-any", OptionType::Boolean},
  };
  return *kPerfRecordOptions;
}

const OptionMap& GetPerfInjectOptions() {
  static const auto* kPerfInjectOptions = new OptionMap{
      {"--itrace", OptionType::OptionalAttachedValue},
      {"--strip", OptionType::Boolean},
  };
  return *kPerfInjectOptions;
}

bool HasControlChars(std::string_view s) {
  return std::any_of(s.begin(), s.end(),
                     [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

// Option values must be non-empty, free of control characters, and must not
// start with '-' so banned flags cannot be smuggled as values.
bool IsValidValue(std::string_view val) {
  return !val.empty() && val[0] != '-' && !HasControlChars(val);
}

bool ValidatePerfCommandLineOptions(
    std::vector<std::string>::const_iterator begin_arg,
    std::vector<std::string>::const_iterator end_arg,
    const OptionMap& options) {
  for (auto args_iter = begin_arg; args_iter != end_arg; ++args_iter) {
    std::string_view arg(*args_iter);
    if (arg.size() < 2 || arg[0] != '-' || arg == "--" ||
        HasControlChars(arg)) {
      return false;
    }

    if (arg[1] == '-') {
      // Long option: --name or --name=value.
      const size_t eq_pos = arg.find('=');
      const std::string_view opt_name = arg.substr(0, eq_pos);
      const auto it = options.find(opt_name);
      if (it == options.end()) {
        return false;
      }
      if (eq_pos != std::string_view::npos) {
        if (it->second == OptionType::Boolean ||
            !IsValidValue(arg.substr(eq_pos + 1))) {
          return false;
        }
      } else if (it->second == OptionType::Value) {
        ++args_iter;
        if (args_iter == end_arg || !IsValidValue(*args_iter)) {
          return false;
        }
      }
    } else {
      // Short option: exact -x only. Reject '=' and bundled/attached values
      // because Linux perf's parse_short_opt does not split on '='.
      if (arg.size() != 2) {
        return false;
      }
      const auto it = options.find(arg);
      if (it == options.end()) {
        return false;
      }
      if (it->second == OptionType::Value) {
        ++args_iter;
        if (args_iter == end_arg || !IsValidValue(*args_iter)) {
          return false;
        }
      }
    }
  }
  return true;
}

}  // namespace

bool ValidatePerfCommandLine(const std::vector<std::string>& args) {
  if (args.size() < 2) {
    return false;
  }
  if (args[0] != "perf") {
    return false;
  }
  if (args[1] == "record") {
    return ValidatePerfCommandLineOptions(args.begin() + 2, args.end(),
                                          GetPerfRecordOptions());
  }
  if (args[1] == "inject") {
    return ValidatePerfCommandLineOptions(args.begin() + 2, args.end(),
                                          GetPerfInjectOptions());
  }
  return false;
}

}  // namespace quipper
