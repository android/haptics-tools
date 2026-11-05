#include "pcm2pwle/pcm_io.h"

#include <string>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/match.h"
#include "pcm2pwle/common_utils.h"
#include "pcm2pwle/converter.h"
#include <sndfile.h>

namespace pcm2pwle {

bool LoadPcmFile(const std::string& filePath, std::vector<double>* data,
                 int* sampleRate) {
  SF_INFO sfinfo = {};
  SNDFILE* sndfile = sf_open(filePath.c_str(), SFM_READ, &sfinfo);
  if (!sndfile) {
    LOG(ERROR) << "Failed to open audio file: " << filePath;
    return false;
  }
  *sampleRate = sfinfo.samplerate;
  std::vector<double> raw(sfinfo.frames * sfinfo.channels);
  sf_count_t readFrames = sf_readf_double(sndfile, raw.data(), sfinfo.frames);
  sf_close(sndfile);

  data->clear();
  data->reserve(readFrames);
  if (absl::EndsWithIgnoreCase(filePath, ".ogg")) {
    if (sfinfo.channels < 2) {
      LOG(ERROR)
          << "OGG file must have at least 2 channels for vibration data: "
          << filePath;
      return false;
    }
    for (sf_count_t i = 0; i < readFrames; ++i) {
      data->push_back(raw[i * sfinfo.channels + 1]);
    }
  } else {
    for (sf_count_t i = 0; i < readFrames; ++i) {
      data->push_back(raw[i * sfinfo.channels]);
    }
  }
  return true;
}

bool RunConversion(const ConversionOptions& options) {
  std::vector<double> data;
  int sampleRate = 0;
  if (!LoadPcmFile(options.pcmFile, &data, &sampleRate)) {
    LOG(ERROR) << "Error loading PCM file: " << options.pcmFile;
    return false;
  }

  auto [pwlePoints, presetInsertPoints] =
      RunPcmToHapticsConversion(data, sampleRate, options.pwleType, options);

  return !GenerateHapticsXml(pwlePoints, options.pwleType, options.outputFile,
                             "2.0", presetInsertPoints)
              .empty();
}

}  // namespace pcm2pwle
