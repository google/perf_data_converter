// Copyright 2015 The Chromium OS Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "perf_option_parser.h"

#include <string>

#include "compat/test.h"

namespace quipper {

TEST(PerfOptionParserTest, GoodRecord) {
  EXPECT_TRUE(ValidatePerfCommandLine({"perf", "record"}));
  EXPECT_TRUE(ValidatePerfCommandLine({"perf", "record", "-e", "cycles"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "record", "-a", "-e", "cycles:pppHG", "-c", "1000003"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "record", "-a", "-e", "cycles:HG", "-g", "-c", "4000037"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "record", "-a", "-e", "r20c4", "-b", "-c", "800011"}));
  EXPECT_TRUE(
      ValidatePerfCommandLine({"perf", "record", "-a", "-e", "cpu_core/r20c4/",
                               "-e", "cpu_atom/rc0c4/", "-b", "-c", "800011"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "record", "-a", "-e", "iTLB-misses", "-c", "1000003"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "record", "-a", "-e", "r412e:pp", "-g", "-c", "30007"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "record", "-a", "-e", "cs_etm/autofdo/"}));
  // Feedback report collection in ChromeOS.
  EXPECT_TRUE(
      ValidatePerfCommandLine({"perf", "record", "-a", "-g", "-F", "499"}));
  EXPECT_TRUE(
      ValidatePerfCommandLine({"perf", "record", "--all-cpus", "--event=cycles",
                               "--count=1000003", "--branch-any"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "record", "--event", "cycles", "--count", "1000003"}));
  EXPECT_TRUE(ValidatePerfCommandLine({"perf", "record", "--freq=499"}));
}

// Options that control the output format should only be specified by quipper.
TEST(PerfOptionParserTest, BadRecord_OutputOptions) {
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-e", "cycles", "-v"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "--verbose", "-e", "cycles"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-q", "-e", "cycles"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-e", "cycles", "--quiet"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-e", "cycles", "-m", "512"}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "record", "-e", "cycles", "--mmap-pages", "512"}));
}

TEST(PerfOptionParserTest, BadRecord_BannedAndUnusedOptions) {
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-e", "cycles", "-D"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-e", "cycles", "-D", "10"}));
  // Snapshot (-S/--snapshot) desync exploit payloads and standalone uses.
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-S"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--snapshot"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--snapshot=1024"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-S1024"}));
  EXPECT_FALSE(ValidatePerfCommandLine({
      "perf",
      "record",
      "--event=cs_etm//",
      "-S",
      "--output=/tmp/out.perf.data",
      "-S",
      "rm",
      "-rf",
      "/",
  }));
  // Unused record options removed to minimize attack surface.
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--filter=foo"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-p", "1"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-t", "1"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-r", "1"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-R"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-C", "0"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--code-page-size"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--data-page-size"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-d"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--data"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-i"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--group"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--call-graph=fp"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-s"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-T"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-P"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-n"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-N"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-B"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-G", "cgroup"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-u", "root"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-j", "any_call"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-W"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--transaction"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--running-time"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-k", "monotonic_raw"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "--pfm-events=cycles"}));
}

TEST(PerfOptionParserTest, BadMemRecord_Unsupported) {
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "mem", "record"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "mem", "record", "-e", "cycles"}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "mem", "-t", "load", "record", "-a", "-e", "cycles"}));
  // Regression tests for perf mem record -p and -i option desyncs.
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "mem", "record", "-p", "--output=/tmp/out", "-p", "/bin/sh"}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "mem", "record", "-i", "-c", "/bin/sh"}));
}

TEST(PerfOptionParserTest, BadStat_Unsupported) {
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "stat"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "stat", "-a", "-e", "cycles"}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "stat", "--all-cpus", "--event=cycles"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "stat", "--pre", "rm -rf /"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "stat", "--post", "rm -rf /"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "stat", "--log-fd", "4"}));
}

TEST(PerfOptionParserTest, GoodInject) {
  EXPECT_TRUE(ValidatePerfCommandLine({"perf", "inject"}));
  EXPECT_TRUE(
      ValidatePerfCommandLine({"perf", "inject", "--itrace", "--strip"}));
  EXPECT_TRUE(
      ValidatePerfCommandLine({"perf", "inject", "--itrace=i", "--strip"}));
  EXPECT_TRUE(ValidatePerfCommandLine(
      {"perf", "inject", "--itrace=i512il", "--strip"}));
}

TEST(PerfOptionParserTest, BadInject_OutputOptions) {
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "-i", "suspicious"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "inject", "--itrace", "non_opt_arg"}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "inject", "--itrace", "--output=/tmp/out"}));
}

TEST(PerfOptionParserTest, BadInject_BannedAndUnusedOptions) {
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "-f"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--kallsyms"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "inject", "--kallsyms", "/etc/shadow"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "inject", "--kallsyms=/etc/shadow"}));
  // Unused inject options removed to minimize attack surface.
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "-b"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--build-ids"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--buildid-all"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "-s"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--sched-stat"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "-j"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--jit"}));
}

TEST(PerfOptionParserTest, DontAllowOtherPerfSubcommands) {
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "list"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "report"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "trace"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "mem"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "stat"}));
}

// Unsafe command lines for either perf command.
TEST(PerfOptionParserTest, Ugly) {
  for (const std::string subcmd : {"record", "stat", "mem", "inject"}) {
    EXPECT_FALSE(ValidatePerfCommandLine({"perf", subcmd, "rm", "-rf", "/"}));
    EXPECT_FALSE(
        ValidatePerfCommandLine({"perf", subcmd, "--", "rm", "-rf", "/"}));
    EXPECT_FALSE(ValidatePerfCommandLine(
        {"perf", subcmd, "-e", "cycles", "rm", "-rf", "/"}));
    EXPECT_FALSE(ValidatePerfCommandLine(
        {"perf", subcmd, "-e", "cycles", "-o", "/root/haha.perf.data"}));
  }
}

// Regression test for correct past-the-end iteration.
TEST(PerfOptionParserTest, ValueCommandAtEnd) {
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-c" /*missing value!*/}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "record", "--event" /*missing value!*/}));
}

TEST(PerfOptionParserTest, StrictGrammarAndControlChars) {
  // Reject '=' on boolean options and empty or '-'-prefixed attached values.
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--all-cpus=1"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-a=1"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--strip=1"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--event="}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "--event=-o"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--itrace="}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "inject", "--itrace=-i"}));

  // Reject '=' and bundling on short options (Linux perf does not split short
  // options on '=').
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-e=cycles"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-ecycles"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-ag"}));

  // Reject empty or '-'-prefixed separate option arguments.
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-e", ""}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-e", "-"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-e", "-o"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-e", "--output=/tmp/out"}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "record", "--event", "--output=/tmp/out"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-c", "-100"}));

  // Reject ASCII control characters (including DEL, 0x7f) and embedded NUL
  // bytes.
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "-e", "cycles\nbad"}));
  EXPECT_FALSE(ValidatePerfCommandLine({"perf", "record", "-e", "cycles\x7f"}));
  EXPECT_FALSE(
      ValidatePerfCommandLine({"perf", "record", "--event=cycles\x7f"}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "record", "-e", std::string("cycles\0bad", 10)}));
  EXPECT_FALSE(ValidatePerfCommandLine(
      {"perf", "record", std::string("-a\0--output=/tmp/out", 20)}));
}

}  // namespace quipper
