#ifndef THIRD_PARTY_ANDROID_HAPTICS_TOOLS_PCM2PWLE_PCM_IO_H_
#define THIRD_PARTY_ANDROID_HAPTICS_TOOLS_PCM2PWLE_PCM_IO_H_

#include <string>
#include <vector>

#include "pcm2pwle/converter.h"

namespace pcm2pwle {

bool LoadPcmFile(const std::string& filePath, std::vector<double>* data,
                 int* sampleRate);

bool RunConversion(const ConversionOptions& options);

}  // namespace pcm2pwle

#endif  // THIRD_PARTY_ANDROID_HAPTICS_TOOLS_PCM2PWLE_PCM_IO_H_
