#include "quipper_lib.h"

#include "compat/test.h"

namespace {

TEST(QuipperLibTest, ValidOldPerfCommandLine) {
  int argc = 6;
  const char* argv[] = {"quipper", "10", "perf", "record", "-e", "cycles"};
  std::vector<std::string> perf_args;
  int perf_duration = 0;

  EXPECT_TRUE(ParseOldPerfArguments(argc, argv, &perf_duration, &perf_args));
  EXPECT_EQ(10, perf_duration);
  for (size_t i = 0; i < perf_args.size(); ++i) {
    EXPECT_EQ(argv[i + 2], perf_args[i]);
  }
}

TEST(QuipperLibTest, InValidOldPerfCommandLine) {
  int argc = 6;
  const char* argv[] = {
      "quipper", "--duration",    "10",   "--perf_path",
      "perf",    "--output_file", "file", "-- record -e cycles"};
  std::vector<std::string> perf_args;
  int perf_duration = 0;

  EXPECT_FALSE(ParseOldPerfArguments(argc, argv, &perf_duration, &perf_args));
}

TEST(QuipperLibTest, RejectsInvalidOldPerfDuration) {
  for (const char* bad_duration :
       {"", "0", "01", "-5", "10s", "abc", "9999999999"}) {
    const char* argv[] = {"quipper", bad_duration, "perf",
                          "record",  "-e",         "cycles"};
    std::vector<std::string> perf_args;
    int perf_duration = 42;
    EXPECT_FALSE(ParseOldPerfArguments(6, argv, &perf_duration, &perf_args));
    EXPECT_EQ(perf_duration, 42);
    EXPECT_TRUE(perf_args.empty());
  }

  const char* null_arg_argv[] = {"quipper", "10", "perf", nullptr};
  std::vector<std::string> perf_args;
  int perf_duration = 42;
  EXPECT_FALSE(
      ParseOldPerfArguments(4, null_arg_argv, &perf_duration, &perf_args));
  EXPECT_EQ(perf_duration, 42);
  EXPECT_TRUE(perf_args.empty());
}

}  // namespace
