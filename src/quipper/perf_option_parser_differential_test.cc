// Copyright 2026 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <errno.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "compat/test.h"
#include "perf_option_parser.h"
#include "scoped_temp_path.h"
#include "test_utils.h"

namespace quipper {
namespace {

constexpr const char* kCanaryFlag = "--quipper-unknown-canary";
constexpr const char* kCanaryName = "quipper-unknown-canary";

struct PerfExecResult {
  int exit_code = -1;
  int exec_errno = 0;
  std::string stderr_output;
};

bool Contains(std::string_view haystack, std::string_view needle) {
  // Abseil is intentionally not used here; see the NOTE in
  // perf_option_parser.h.
  
  return haystack.find(needle) != std::string_view::npos;
}

std::string JoinArgs(const std::vector<std::string>& args) {
  std::string joined;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0) {
      joined.push_back(' ');
    }
    joined.append(args[i]);
  }
  return joined;
}

// Runs |args| directly via execve with a minimal environment (PERF_CONFIG set
// to /dev/null so user configs cannot alter option parsing) and captures
// stderr.
PerfExecResult RunPerfCaptureStderr(const std::vector<std::string>& args) {
  PerfExecResult result;
  if (args.empty()) {
    return result;
  }

  int stderr_pipe[2];
  if (pipe(stderr_pipe) != 0) {
    result.exec_errno = errno;
    return result;
  }

  int errno_pipe[2];
  if (pipe(errno_pipe) != 0) {
    result.exec_errno = errno;
    close(stderr_pipe[0]);
    close(stderr_pipe[1]);
    return result;
  }
  if (fcntl(errno_pipe[1], F_SETFD, FD_CLOEXEC) != 0) {
    result.exec_errno = errno;
    close(stderr_pipe[0]);
    close(stderr_pipe[1]);
    close(errno_pipe[0]);
    close(errno_pipe[1]);
    return result;
  }

  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (const std::string& arg : args) {
    argv.push_back(const_cast<char*>(arg.c_str()));
  }
  argv.push_back(nullptr);

  char perf_config_env[] = "PERF_CONFIG=/dev/null";
  char* envp[] = {perf_config_env, nullptr};

  const pid_t child = fork();
  if (child < 0) {
    result.exec_errno = errno;
    close(stderr_pipe[0]);
    close(stderr_pipe[1]);
    close(errno_pipe[0]);
    close(errno_pipe[1]);
    return result;
  }

  if (child == 0) {
    close(stderr_pipe[0]);
    close(errno_pipe[0]);

    const int devnull_in = open("/dev/null", O_RDONLY);
    const int devnull_out = open("/dev/null", O_WRONLY);
    if (devnull_in < 0 || devnull_out < 0 || dup2(devnull_in, 0) < 0 ||
        dup2(devnull_out, 1) < 0 || dup2(stderr_pipe[1], 2) < 0) {
      const int err = errno;
      (void)write(errno_pipe[1], &err, sizeof(err));
      std::_Exit(127);
    }
    close(devnull_in);
    close(devnull_out);
    close(stderr_pipe[1]);

    execve(argv[0], argv.data(), envp);
    const int err = errno;
    (void)write(errno_pipe[1], &err, sizeof(err));
    close(errno_pipe[1]);
    std::_Exit(127);
  }

  close(stderr_pipe[1]);
  close(errno_pipe[1]);

  char buf[4096];
  for (;;) {
    const ssize_t n = read(stderr_pipe[0], buf, sizeof(buf));
    if (n > 0) {
      result.stderr_output.append(buf, static_cast<size_t>(n));
    } else if (n == 0) {
      break;
    } else if (errno != EINTR) {
      break;
    }
  }
  close(stderr_pipe[0]);

  int child_errno = 0;
  ssize_t err_bytes = 0;
  do {
    err_bytes = read(errno_pipe[0], &child_errno, sizeof(child_errno));
  } while (err_bytes < 0 && errno == EINTR);
  close(errno_pipe[0]);

  int status = 0;
  while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }

  if (err_bytes == static_cast<ssize_t>(sizeof(child_errno))) {
    result.exec_errno = child_errno;
    return result;
  }
  if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.exit_code = -WTERMSIG(status);
  }
  return result;
}

std::vector<std::vector<std::string>> AllowlistedRecordInputs() {
  return {
      {"perf", "record"},
      {"perf", "record", "-a"},
      {"perf", "record", "--all-cpus"},
      {"perf", "record", "-e", "cycles"},
      {"perf", "record", "--event=cycles:pppHG"},
      {"perf", "record", "-e", "cpu-clock"},
      {"perf", "record", "-e", "r20c4"},
      {"perf", "record", "-e", "iTLB-misses"},
      {"perf", "record", "-c", "1000003"},
      {"perf", "record", "--count=1000003"},
      {"perf", "record", "-F", "499"},
      {"perf", "record", "--freq=499"},
      {"perf", "record", "-g"},
      {"perf", "record", "-b"},
      {"perf", "record", "--branch-any"},
      {"perf", "record", "-a", "-e", "cycles:pppHG", "-c", "1000003", "-g",
       "-b"},
      {"perf", "record", "-a", "-g", "-F", "499"},
  };
}

bool IsFileReadable(const char* path) {
  const int fd = open(path, O_RDONLY);
  if (fd < 0) {
    return false;
  }
  char byte = 0;
  const ssize_t n = read(fd, &byte, 1);
  close(fd);
  return n == 1;
}

// Compares quipper's parser with whichever perf binary GetPerfPath() returns.
// A change in how perf parses options is therefore caught only when that
// binary changes, and nothing is checked when it is not executable.
class PerfOptionParserDifferentialTest : public ::testing::Test {
 protected:
  void SetUp() override {
    perf_path_ = GetPerfPath();
    if (access(perf_path_.c_str(), X_OK) != 0) {
      GTEST_SKIP() << "perf binary is not executable at " << perf_path_ << " ("
                   << std::strerror(errno) << ")";
    }
  }

  void ExpectRecordInputAcceptedByPerf(const std::vector<std::string>& input,
                                       const std::string& output_path) const {
    const std::optional<ParsedPerfCommand> parsed = ParsePerfCommandLine(input);
    ASSERT_TRUE(parsed.has_value()) << JoinArgs(input);
    ASSERT_EQ(parsed->subcommand, PerfSubcommand::kRecord) << JoinArgs(input);

    std::vector<std::string> cmd = {
        perf_path_, "record", "--dry-run", "-o", output_path,
    };
    cmd.insert(cmd.end(), parsed->canonical_options.begin(),
               parsed->canonical_options.end());
    cmd.emplace_back("--");
    cmd.emplace_back("/bin/true");

    const PerfExecResult res = RunPerfCaptureStderr(cmd);
    EXPECT_EQ(res.exec_errno, 0) << JoinArgs(cmd);
    EXPECT_EQ(res.exit_code, 0)
        << "cmd: " << JoinArgs(cmd) << "\nstderr: " << res.stderr_output;
  }

  void ExpectRecordInputDoesNotShiftArgvBoundary(
      const std::vector<std::string>& input) const {
    const std::optional<ParsedPerfCommand> parsed = ParsePerfCommandLine(input);
    ASSERT_TRUE(parsed.has_value()) << JoinArgs(input);

    std::vector<std::string> cmd = {
        perf_path_, "record", "--dry-run", "-o", "/dev/null",
    };
    cmd.insert(cmd.end(), parsed->canonical_options.begin(),
               parsed->canonical_options.end());
    cmd.emplace_back(kCanaryFlag);
    cmd.emplace_back("--");
    cmd.emplace_back("/bin/true");

    const PerfExecResult res = RunPerfCaptureStderr(cmd);
    EXPECT_EQ(res.exec_errno, 0) << JoinArgs(cmd);
    EXPECT_NE(res.exit_code, 0) << JoinArgs(cmd);
    EXPECT_TRUE(Contains(res.stderr_output, "unknown option") &&
                Contains(res.stderr_output, kCanaryName))
        << "cmd: " << JoinArgs(cmd) << "\nstderr: " << res.stderr_output;
  }

  std::string perf_path_;
};

TEST_F(PerfOptionParserDifferentialTest, RecordCanonicalOptionsAcceptedByPerf) {
  ScopedTempFile output_file;
  ASSERT_FALSE(output_file.path().empty());

  for (const auto& input : AllowlistedRecordInputs()) {
    ExpectRecordInputAcceptedByPerf(input, output_file.path());
  }
}

// Linux perf record --dry-run does not execute the target command, so placing
// an unknown option immediately after the canonical options (without "--")
// checks both that no canonical option consumed the next argv token as its
// value and that none ended option parsing early.
TEST_F(PerfOptionParserDifferentialTest,
       RecordCanonicalOptionsDoNotShiftArgvBoundary) {
  for (const auto& input : AllowlistedRecordInputs()) {
    ExpectRecordInputDoesNotShiftArgvBoundary(input);
  }
}

TEST_F(PerfOptionParserDifferentialTest,
       RecordFreqMaxAcceptedWhenMaxSampleRateSysctlReadable) {
  constexpr const char* kMaxSampleRatePath =
      "/proc/sys/kernel/perf_event_max_sample_rate";
  if (!IsFileReadable(kMaxSampleRatePath)) {
    GTEST_SKIP() << kMaxSampleRatePath << " is not readable";
  }

  ScopedTempFile output_file;
  ASSERT_FALSE(output_file.path().empty());
  const std::vector<std::string> input = {"perf", "record", "-F", "max"};
  ExpectRecordInputAcceptedByPerf(input, output_file.path());
  ExpectRecordInputDoesNotShiftArgvBoundary(input);
}

TEST_F(PerfOptionParserDifferentialTest, InjectCanonicalOptionsAcceptedByPerf) {
  ScopedTempFile output_file;
  ASSERT_FALSE(output_file.path().empty());
  const std::string input_path =
      GetTestInputFilePath("perf.data.singleprocess-3.8");

  // Standalone --strip is rejected semantically by perf inject without
  // --itrace, so its option-arity check lives in the canary test below.
  const std::vector<std::vector<std::string>> inputs = {
      {"perf", "inject", "--itrace"},
      {"perf", "inject", "--itrace=i512il"},
      {"perf", "inject", "--itrace", "--strip"},
      {"perf", "inject", "--itrace=i512il", "--strip"},
  };

  for (const auto& input : inputs) {
    const std::optional<ParsedPerfCommand> parsed = ParsePerfCommandLine(input);
    ASSERT_TRUE(parsed.has_value()) << JoinArgs(input);
    ASSERT_EQ(parsed->subcommand, PerfSubcommand::kInject) << JoinArgs(input);

    std::vector<std::string> cmd = {
        perf_path_, "inject", "-o", output_file.path(), "-f", "-i", input_path,
    };
    cmd.insert(cmd.end(), parsed->canonical_options.begin(),
               parsed->canonical_options.end());

    const PerfExecResult res = RunPerfCaptureStderr(cmd);
    EXPECT_EQ(res.exec_errno, 0) << JoinArgs(cmd);
    EXPECT_EQ(res.exit_code, 0)
        << "cmd: " << JoinArgs(cmd) << "\nstderr: " << res.stderr_output;
  }
}

TEST_F(PerfOptionParserDifferentialTest,
       InjectCanonicalOptionsDoNotShiftArgvBoundary) {
  const std::vector<std::vector<std::string>> inputs = {
      {"perf", "inject", "--itrace"},
      {"perf", "inject", "--itrace=i512il"},
      {"perf", "inject", "--strip"},
      {"perf", "inject", "--itrace=i512il", "--strip"},
  };

  for (const auto& input : inputs) {
    const std::optional<ParsedPerfCommand> parsed = ParsePerfCommandLine(input);
    ASSERT_TRUE(parsed.has_value()) << JoinArgs(input);

    std::vector<std::string> cmd = {
        perf_path_, "inject", "-o", "/dev/null", "-f", "-i", "/dev/null",
    };
    cmd.insert(cmd.end(), parsed->canonical_options.begin(),
               parsed->canonical_options.end());
    cmd.emplace_back(kCanaryFlag);

    const PerfExecResult res = RunPerfCaptureStderr(cmd);
    EXPECT_EQ(res.exec_errno, 0) << JoinArgs(cmd);
    EXPECT_NE(res.exit_code, 0) << JoinArgs(cmd);
    EXPECT_TRUE(Contains(res.stderr_output, "unknown option") &&
                Contains(res.stderr_output, kCanaryName))
        << "cmd: " << JoinArgs(cmd) << "\nstderr: " << res.stderr_output;
  }
}

// Negative controls verifying that the unknown-option canary actually stops
// firing if a preceding token swallows the next argument or ends option
// parsing.
TEST_F(PerfOptionParserDifferentialTest,
       CanaryDetectsArityMismatchAndStoppedParsing) {
  const PerfExecResult record_swallowed =
      RunPerfCaptureStderr({perf_path_, "record", "--dry-run", "-o",
                            "/dev/null", "-e", kCanaryFlag, "--", "/bin/true"});
  EXPECT_EQ(record_swallowed.exec_errno, 0);
  EXPECT_FALSE(Contains(record_swallowed.stderr_output, "unknown option"))
      << record_swallowed.stderr_output;

  const PerfExecResult record_stopped = RunPerfCaptureStderr(
      {perf_path_, "record", "--dry-run", "-o", "/dev/null", "--all-cpus",
       "/nonexistent-canary-cmd", kCanaryFlag});
  EXPECT_EQ(record_stopped.exec_errno, 0);
  EXPECT_EQ(record_stopped.exit_code, 0) << record_stopped.stderr_output;
  EXPECT_FALSE(Contains(record_stopped.stderr_output, "unknown option"))
      << record_stopped.stderr_output;

  const PerfExecResult inject_swallowed = RunPerfCaptureStderr(
      {perf_path_, "inject", "-o", "/dev/null", "-f", "-i", kCanaryFlag});
  EXPECT_EQ(inject_swallowed.exec_errno, 0);
  EXPECT_FALSE(Contains(inject_swallowed.stderr_output, "unknown option"))
      << inject_swallowed.stderr_output;
}

// Verifies the core assumption behind canonical "--long=value" emission: if a
// future perf release changes a value option into a boolean, passing "=value"
// fails closed rather than shifting argument boundaries.
TEST_F(PerfOptionParserDifferentialTest,
       BooleanFlagWithAttachedValueFailsClosed) {
  const PerfExecResult record_res =
      RunPerfCaptureStderr({perf_path_, "record", "--dry-run", "-o",
                            "/dev/null", "--all-cpus=1", "--", "/bin/true"});
  EXPECT_EQ(record_res.exec_errno, 0);
  EXPECT_NE(record_res.exit_code, 0);
  EXPECT_TRUE(Contains(record_res.stderr_output, "takes no value"))
      << record_res.stderr_output;

  const PerfExecResult inject_res =
      RunPerfCaptureStderr({perf_path_, "inject", "-o", "/dev/null", "-f", "-i",
                            "/dev/null", "--strip=1"});
  EXPECT_EQ(inject_res.exec_errno, 0);
  EXPECT_NE(inject_res.exit_code, 0);
  EXPECT_TRUE(Contains(inject_res.stderr_output, "takes no value"))
      << inject_res.stderr_output;
}

}  // namespace
}  // namespace quipper
