// Copyright 2015 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.
#include "perf_option_parser.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quipper {

namespace {

constexpr size_t kMaxArgs = 64;
constexpr size_t kMaxArgLength = 256;
constexpr uint64_t kMaxSamplingFreqHz = 1000000;
constexpr size_t kMaxItraceLength = 64;

enum class OptionType {
  kBoolean,                // Has no value; rejects '='.
  kValue,                  // Requires --opt=val or --opt/-o <val>.
  kOptionalAttachedValue,  // Optional attached value (--opt[=val]);
                           // never consumes the next argument.
};

struct OptionSpec {
  std::string_view short_name;
  std::string_view long_name;
  std::string_view canonical_flag;
  OptionType type;
  bool (*validator)(std::string_view);
  size_t max_occurrences;
};

constexpr bool IsAsciiDigit(char c) { return c >= '0' && c <= '9'; }

constexpr bool IsAsciiLower(char c) { return c >= 'a' && c <= 'z'; }

constexpr bool IsAsciiUpper(char c) { return c >= 'A' && c <= 'Z'; }

constexpr bool IsAsciiAlpha(char c) {
  return IsAsciiLower(c) || IsAsciiUpper(c);
}

constexpr bool IsAsciiAlnum(char c) {
  return IsAsciiAlpha(c) || IsAsciiDigit(c);
}

constexpr char ToAsciiLower(char c) {
  return IsAsciiUpper(c) ? static_cast<char>(c - 'A' + 'a') : c;
}

bool HasControlChars(std::string_view s) {
  return std::any_of(s.begin(), s.end(),
                     [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

bool EndsWithIgnoreCase(std::string_view s, std::string_view suffix) {
  if (s.size() < suffix.size()) {
    return false;
  }
  const size_t offset = s.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    if (ToAsciiLower(s[offset + i]) != ToAsciiLower(suffix[i])) {
      return false;
    }
  }
  return true;
}

// Overflow-checked base-10 unsigned integer parser avoiding locale-dependent
// conversions, exceptions, and leading-zero octal ambiguity.
std::optional<uint64_t> ParseUint64(std::string_view s) {
  if (s.empty()) {
    return std::nullopt;
  }
  if (s.size() > 1 && s[0] == '0') {
    return std::nullopt;
  }
  uint64_t value = 0;
  for (char c : s) {
    if (!IsAsciiDigit(c)) {
      return std::nullopt;
    }
    const uint64_t digit = static_cast<uint64_t>(c - '0');
    if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10) {
      return std::nullopt;
    }
    value = value * 10 + digit;
  }
  return value;
}

bool IsValidPositiveCount(std::string_view s) {
  std::optional<uint64_t> val = ParseUint64(s);
  return val.has_value() && *val >= 1 &&
         *val <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
}

bool IsValidFreq(std::string_view s) {
  if (s == "max") {
    return true;
  }
  std::optional<uint64_t> val = ParseUint64(s);
  return val.has_value() && *val >= 1 && *val <= kMaxSamplingFreqHz;
}

bool HasDisallowedBpfSuffix(std::string_view token) {
  static constexpr std::array<std::string_view, 5> kBpfSuffixes = {
      ".o", ".c", ".bpf", ".obj", ".bc",
  };
  for (std::string_view suffix : kBpfSuffixes) {
    if (EndsWithIgnoreCase(token, suffix)) {
      return true;
    }
  }
  return false;
}

bool IsAllowedEventChar(char c) {
  if (IsAsciiAlnum(c)) {
    return true;
  }
  switch (c) {
    case '_':
    case '-':
    case '.':
    case ':':
    case '/':
    case ',':
    case '=':
    case '{':
    case '}':
    case '@':
      return true;
    default:
      return false;
  }
}

bool IsEventDelimiter(char c) {
  switch (c) {
    case ',':
    case '{':
    case '}':
    case ':':
    case '/':
    case '=':
      return true;
    default:
      return false;
  }
}

// Validates PMU event specifiers (such as "cycles:pppHG", "iTLB-misses",
// "cpu_core/r20c4/", "cpu/event=0xd0,umask=0x81/pp", "cs_etm/autofdo/",
// "cs_etm/@tmc_etr0/", and "{cycles,cs_etm//}") while blocking leading flags,
// path traversal, shell characters, and BPF object or source suffixes (.o, .c,
// .bpf, .obj, .bc).
bool IsValidEventSpecifier(std::string_view s) {
  if (s.empty() || s.size() > kMaxArgLength) {
    return false;
  }
  // A leading '-' would be read as a flag, and a leading '/' or '.' as a path
  // such as "/tmp/foo" or "./foo".
  if (s[0] == '-' || s[0] == '/' || s[0] == '.') {
    return false;
  }
  // Abseil is intentionally not used here; see the NOTE in the header.
  
  if (s.find("..") != std::string_view::npos) {
    return false;
  }

  int brace_depth = 0;
  size_t brace_content_start = 0;
  size_t token_start = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (!IsAllowedEventChar(c)) {
      return false;
    }
    if (c == '{') {
      if (brace_depth > 0) {
        return false;
      }
      brace_depth = 1;
      brace_content_start = i + 1;
    } else if (c == '}') {
      if (brace_depth == 0 || i == brace_content_start) {
        return false;
      }
      brace_depth = 0;
    }
    if (IsEventDelimiter(c)) {
      if (HasDisallowedBpfSuffix(s.substr(token_start, i - token_start))) {
        return false;
      }
      token_start = i + 1;
    }
  }
  if (brace_depth != 0) {
    return false;
  }
  if (HasDisallowedBpfSuffix(s.substr(token_start))) {
    return false;
  }
  return true;
}

bool IsValidItrace(std::string_view s) {
  if (s.empty()) {
    return true;
  }
  if (s.size() > kMaxItraceLength) {
    return false;
  }
  return std::all_of(s.begin(), s.end(), IsAsciiAlnum);
}

// Option tables are restricted to the flags actively used by ChromeOS.
constexpr std::array<OptionSpec, 6> kPerfRecordOptions = {{
    {"-e", "--event", "--event", OptionType::kValue, &IsValidEventSpecifier,
     16},
    {"-a", "--all-cpus", "--all-cpus", OptionType::kBoolean, nullptr, 1},
    {"-c", "--count", "--count", OptionType::kValue, &IsValidPositiveCount, 1},
    {"-F", "--freq", "--freq", OptionType::kValue, &IsValidFreq, 1},
    {"-g", "", "-g", OptionType::kBoolean, nullptr, 1},
    {"-b", "--branch-any", "--branch-any", OptionType::kBoolean, nullptr, 1},
}};

constexpr std::array<OptionSpec, 2> kPerfInjectOptions = {{
    {"", "--itrace", "--itrace", OptionType::kOptionalAttachedValue,
     &IsValidItrace, 1},
    {"", "--strip", "--strip", OptionType::kBoolean, nullptr, 1},
}};

template <size_t N>
std::optional<size_t> FindLongOption(const std::array<OptionSpec, N>& specs,
                                     std::string_view opt_name) {
  for (size_t i = 0; i < N; ++i) {
    if (!specs[i].long_name.empty() && specs[i].long_name == opt_name) {
      return i;
    }
  }
  return std::nullopt;
}

template <size_t N>
std::optional<size_t> FindShortOption(const std::array<OptionSpec, N>& specs,
                                      std::string_view opt_name) {
  for (size_t i = 0; i < N; ++i) {
    if (!specs[i].short_name.empty() && specs[i].short_name == opt_name) {
      return i;
    }
  }
  return std::nullopt;
}

// Separate option arguments must be non-empty, within kMaxArgLength, free of
// control characters, and must not start with '-' so banned flags cannot be
// smuggled as values.
bool IsValidSeparateValue(std::string_view val) {
  return !val.empty() && val.size() <= kMaxArgLength && val[0] != '-' &&
         !HasControlChars(val);
}

// Appends the canonical "<flag>=<value>" token to |out|. Fails if the token
// would exceed kMaxArgLength, so every spelling of an option accepts the same
// values and canonical output is always accepted when parsed again.
bool AppendCanonicalValueOption(std::string_view flag, std::string_view value,
                                std::vector<std::string>* out) {
  if (flag.size() + 1 + value.size() > kMaxArgLength) {
    return false;
  }
  std::string canonical;
  canonical.reserve(flag.size() + 1 + value.size());
  canonical.append(flag);
  canonical.push_back('=');
  canonical.append(value);
  out->push_back(std::move(canonical));
  return true;
}

template <size_t N>
bool ParseSubcommandOptions(std::vector<std::string>::const_iterator begin_arg,
                            std::vector<std::string>::const_iterator end_arg,
                            const std::array<OptionSpec, N>& specs,
                            ParsedPerfCommand* parsed) {
  std::array<size_t, N> occurrences{};

  for (auto args_iter = begin_arg; args_iter != end_arg; ++args_iter) {
    const std::string_view arg(*args_iter);
    if (arg.size() < 2 || arg.size() > kMaxArgLength || arg[0] != '-' ||
        arg == "--" || HasControlChars(arg)) {
      return false;
    }

    std::optional<size_t> spec_idx;
    std::optional<std::string_view> value;

    if (arg[1] == '-') {
      // Long option: --name or --name=value.
      const size_t eq_pos = arg.find('=');
      const std::string_view opt_name = arg.substr(0, eq_pos);
      spec_idx = FindLongOption(specs, opt_name);
      if (!spec_idx.has_value()) {
        return false;
      }
      const OptionSpec& spec = specs[*spec_idx];
      if (eq_pos != std::string_view::npos) {
        if (spec.type == OptionType::kBoolean) {
          return false;
        }
        value = arg.substr(eq_pos + 1);
        if (value->empty()) {
          return false;
        }
      } else if (spec.type == OptionType::kValue) {
        ++args_iter;
        if (args_iter == end_arg || !IsValidSeparateValue(*args_iter)) {
          return false;
        }
        value = *args_iter;
      }
    } else {
      // Short option: exact -x only. Reject '=' and bundled/attached values
      // because Linux perf's parse_short_opt does not split on '='.
      if (arg.size() != 2) {
        return false;
      }
      spec_idx = FindShortOption(specs, arg);
      if (!spec_idx.has_value()) {
        return false;
      }
      const OptionSpec& spec = specs[*spec_idx];
      if (spec.type == OptionType::kValue) {
        ++args_iter;
        if (args_iter == end_arg || !IsValidSeparateValue(*args_iter)) {
          return false;
        }
        value = *args_iter;
      }
    }

    const OptionSpec& spec = specs[*spec_idx];
    if (++occurrences[*spec_idx] > spec.max_occurrences) {
      return false;
    }

    if (spec.type == OptionType::kBoolean) {
      parsed->canonical_options.emplace_back(spec.canonical_flag);
    } else if (spec.type == OptionType::kValue) {
      if (!value.has_value() || spec.validator == nullptr ||
          !spec.validator(*value)) {
        return false;
      }
      if (spec.canonical_flag == "--event" &&
          value->find("cs_etm") != std::string_view::npos) {
        parsed->has_etm_event = true;
      }
      if (!AppendCanonicalValueOption(spec.canonical_flag, *value,
                                      &parsed->canonical_options)) {
        return false;
      }
    } else {
      // OptionType::kOptionalAttachedValue.
      const std::string_view attached = value.value_or(std::string_view{});
      if (spec.validator == nullptr || !spec.validator(attached)) {
        return false;
      }
      if (attached.empty()) {
        parsed->canonical_options.emplace_back(spec.canonical_flag);
      } else if (!AppendCanonicalValueOption(spec.canonical_flag, attached,
                                             &parsed->canonical_options)) {
        return false;
      }
    }
  }

  return true;
}

}  // namespace

const char* PerfSubcommandName(PerfSubcommand subcommand) {
  switch (subcommand) {
    case PerfSubcommand::kRecord:
      return "record";
    case PerfSubcommand::kInject:
      return "inject";
  }
  return "";
}

std::optional<ParsedPerfCommand> ParsePerfCommandLine(
    const std::vector<std::string>& args) {
  if (args.size() < 2 || args.size() > kMaxArgs) {
    return std::nullopt;
  }
  if (args[0] != "perf") {
    return std::nullopt;
  }

  ParsedPerfCommand parsed;
  if (args[1] == "record") {
    parsed.subcommand = PerfSubcommand::kRecord;
    if (!ParseSubcommandOptions(args.begin() + 2, args.end(),
                                kPerfRecordOptions, &parsed)) {
      return std::nullopt;
    }
    return parsed;
  }
  if (args[1] == "inject") {
    parsed.subcommand = PerfSubcommand::kInject;
    if (!ParseSubcommandOptions(args.begin() + 2, args.end(),
                                kPerfInjectOptions, &parsed)) {
      return std::nullopt;
    }
    return parsed;
  }
  return std::nullopt;
}

bool ValidatePerfCommandLine(const std::vector<std::string>& args) {
  return ParsePerfCommandLine(args).has_value();
}

}  // namespace quipper
