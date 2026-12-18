#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/flags/usage_config.h"
#include "absl/log/globals.h"
#include "absl/log/initialize.h"
#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/string_view.h"
#include "pcm2pwle/common_utils.h"
#include "pcm2pwle/converter.h"
#include "pcm2pwle/pcm_io.h"
#include "pcm2pwle/visualizer.h"

ABSL_FLAG(std::string, pcm, "", "Path to input PCM file (.wav or .ogg)");
ABSL_FLAG(std::string, output, "",
          "Output file path: Haptics XML for convert; .png, .jpg/.jpeg, or "
          ".svg for visualize, defaulting to .png");
ABSL_FLAG(std::string, pwle_type, "basic_pwle",
          "Type of PWLE to generate (basic_pwle or advanced_pwle)");
ABSL_FLAG(double, crop_s, -1.0,
          "Duration in seconds to keep from the beginning of the file");
ABSL_FLAG(double, error_threshold, 0.01,
          "Error threshold for PWLE RDP extraction");
ABSL_FLAG(
    double, pulse_to_neighbor_ratio, 5.0,
    "Amplitude ratio threshold against neighbor max required for a pulse");
ABSL_FLAG(
    double, amp_ratio_threshold, 0.05,
    "Amplitude ratio threshold against absolute max required for a pulse");
ABSL_FLAG(double, preset_freq_threshold, 100.0,
          "Frequency threshold in Hz above which a pulse is detected as a "
          "CLICK preset");
ABSL_FLAG(std::string, pwle, "", "Path to Haptics XML file for visualization");
ABSL_FLAG(std::string, xml, "", "Alias for --pwle");
ABSL_FLAG(int, sample_rate, 0, "Sample rate override for visualization");
ABSL_FLAG(std::vector<std::string>, freq_profile,
          std::vector<std::string>({"50", "136", "174"}),
          "Comma-separated frequency profile in Hz: min,resonant,max, where "
          "0 < min <= resonant <= max");

namespace {

bool ParseFreqProfileFlag(const std::vector<std::string>& prof,
                          pcm2pwle::FreqProfileObject* freqProfile) {
  if (prof.empty()) return true;
  if (prof.size() != 3) {
    LOG(ERROR) << "--freq_profile must have exactly 3 comma-separated "
                  "numbers (min,resonant,max).\n";
    return false;
  }
  double min = 0.0;
  double res = 0.0;
  double max = 0.0;
  if (!absl::SimpleAtod(prof[0], &min) || !absl::SimpleAtod(prof[1], &res) ||
      !absl::SimpleAtod(prof[2], &max) || !std::isfinite(min) ||
      !std::isfinite(res) || !std::isfinite(max) || min <= 0.0 || min > res ||
      res > max) {
    LOG(ERROR) << "Invalid --freq_profile: values must be finite positive "
                  "numbers with 0 < min <= resonant <= max.\n";
    return false;
  }
  freqProfile->minFrequencyHz = min;
  freqProfile->resonantFrequencyHz = res;
  freqProfile->maxFrequencyHz = max;
  return true;
}

}  // namespace

int main(int argc, char* argv[]) {
  absl::FlagsUsageConfig usage_config;
  usage_config.normalize_filename = [](absl::string_view filename) {
    auto pos = filename.find_last_of("\\/");
    if (pos != absl::string_view::npos) {
      filename.remove_prefix(pos + 1);
    }
    if (filename == "pcm2pwle_cc.cc") {
      return std::string("pcm2pwle");
    }
    return std::string(filename);
  };
  auto is_pcm2pwle_file = [](absl::string_view filename) {
    return filename == "pcm2pwle" ||
           absl::StrContains(filename, "pcm2pwle_cc.cc");
  };
  usage_config.contains_help_flags = is_pcm2pwle_file;
  usage_config.contains_helpshort_flags = is_pcm2pwle_file;
  usage_config.contains_helppackage_flags = is_pcm2pwle_file;
  absl::SetFlagsUsageConfig(usage_config);
  absl::SetProgramUsageMessage(
      "Usage:\n"
      "  pcm2pwle convert --pcm=<path> --output=<path> [options]\n"
      "  pcm2pwle visualize --output=<path> [--pcm=<path>] [--pwle=<path>] [options]");
  absl::InitializeLog();
  absl::SetStderrThreshold(absl::LogSeverityAtLeast::kWarning);
  std::vector<char*> positional_args = absl::ParseCommandLine(argc, argv);

  if (positional_args.size() < 2) {
    std::cerr << "Usage:\n"
              << "  pcm2pwle convert --pcm=<path> --output=<path> [options]\n"
              << "  pcm2pwle visualize --output=<path> [--pcm=<path>] "
                 "[--pwle=<path>] [options]\n";
    return 1;
  }

  std::string command = positional_args[1];

  if (command == "visualize") {
    pcm2pwle::VisualizerOptions options;
    options.pcmFile = absl::GetFlag(FLAGS_pcm);
    options.pwleFile = absl::GetFlag(FLAGS_pwle);
    if (options.pwleFile.empty()) {
      options.pwleFile = absl::GetFlag(FLAGS_xml);
    }
    options.outputFile = absl::GetFlag(FLAGS_output);
    int sr = absl::GetFlag(FLAGS_sample_rate);
    if (sr > 0) {
      options.sampleRate = sr;
    }
    options.cropS = absl::GetFlag(FLAGS_crop_s);
    if (!ParseFreqProfileFlag(absl::GetFlag(FLAGS_freq_profile),
                              &options.freqProfile)) {
      return 1;
    }

    if (options.outputFile.empty()) {
      LOG(ERROR) << "--output is required for visualize.\n";
      return 1;
    }

    if (!pcm2pwle::RunVisualization(options)) {
      return 1;
    }
    return 0;
  }

  if (command != "convert") {
    std::cerr << "Available commands: convert, visualize\n";
    return 1;
  }

  pcm2pwle::ConversionOptions options;
  options.pcmFile = absl::GetFlag(FLAGS_pcm);
  options.outputFile = absl::GetFlag(FLAGS_output);
  options.pwleType = absl::GetFlag(FLAGS_pwle_type);
  options.cropS = absl::GetFlag(FLAGS_crop_s);
  options.errorThreshold = absl::GetFlag(FLAGS_error_threshold);
  options.pulseToNeighborRatio = absl::GetFlag(FLAGS_pulse_to_neighbor_ratio);
  options.ampRatioThreshold = absl::GetFlag(FLAGS_amp_ratio_threshold);
  options.presetFreqThreshold = absl::GetFlag(FLAGS_preset_freq_threshold);

  if (options.pwleType != "basic_pwle" &&
      options.pwleType != "advanced_pwle") {
    LOG(ERROR) << "Invalid --pwle_type: '" << options.pwleType
               << "'. Must be 'basic_pwle' or 'advanced_pwle'.\n";
    return 1;
  }

  if (!ParseFreqProfileFlag(absl::GetFlag(FLAGS_freq_profile),
                            &options.freqProfile)) {
    return 1;
  }

  if (options.pcmFile.empty() || options.outputFile.empty()) {
    LOG(ERROR) << "--pcm and --output are required.\n";
    return 1;
  }

  if (!pcm2pwle::RunConversion(options)) {
    return 1;
  }

  return 0;
}
