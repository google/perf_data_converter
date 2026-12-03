// Copyright 2018 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#include "quipper_lib.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "perf_option_parser.h"

namespace {

bool ParsePositiveInt(std::string_view s, int* out) {
  if (s.empty() || (s.size() > 1 && s[0] == '0')) {
    return false;
  }
  int64_t val = 0;
  for (char c : s) {
    if (c < '0' || c > '9') {
      return false;
    }
    val = val * 10 + (c - '0');
    if (val > std::numeric_limits<int>::max()) {
      return false;
    }
  }
  if (val <= 0) {
    return false;
  }
  *out = static_cast<int>(val);
  return true;
}

}  // namespace

bool ParseOldPerfArguments(int argc, const char* argv[], int* duration,
                           std::vector<std::string>* perf_args) {
  if (argc < 3 || argv == nullptr || duration == nullptr ||
      perf_args == nullptr || argv[1] == nullptr) {
    return false;
  }

  int parsed_duration = 0;
  if (!ParsePositiveInt(argv[1], &parsed_duration)) {
    return false;
  }

  std::vector<std::string> parsed_args;
  parsed_args.reserve(static_cast<size_t>(argc - 2));
  for (int i = 2; i < argc; i++) {
    if (argv[i] == nullptr) {
      return false;
    }
    parsed_args.emplace_back(argv[i]);
  }

  if (!quipper::ValidatePerfCommandLine(parsed_args)) {
    return false;
  }

  *duration = parsed_duration;
  *perf_args = std::move(parsed_args);
  return true;
}
