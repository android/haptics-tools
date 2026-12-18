#include "pcm2pwle/common_utils.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/log/log.h"
#include "absl/strings/numbers.h"
#include "absl/strings/string_view.h"
#include "pcm2pwle/dsp_utils.h"

namespace pcm2pwle {

double PerceivedIntensity(double amp, double freq) {
  double f = freq;
  if (f < 50.0) {
    f = 50.0;
  }
  double fLog = std::log10(f);
  double k = 267.0 - 373.0 * fLog + 177.0 * std::pow(fLog, 2) -
             27.8 * std::pow(fLog, 3);
  double e =
      -2.28 + 8.04 * fLog - 5.48 * std::pow(fLog, 2) + 1.1 * std::pow(fLog, 3);
  return k * std::pow(std::max(0.0, amp), e);
}

std::vector<std::pair<int, int>> ZeroOutLowAmplitudeChunks(
    const std::vector<double>& data, double rate,
    double amplitudeThresholdFraction, double durationThresholdMs,
    std::optional<double> ampMax) {
  int n = data.size();
  if (n == 0) return {};
  double maxAbs = ampMax.value_or(0.0);
  if (maxAbs == 0.0) {
    for (size_t i = 0; i < data.size(); ++i) {
      double absVal = std::abs(data[i]);
      if (absVal > maxAbs) {
        maxAbs = absVal;
      }
    }
  }
  double threshold =
      amplitudeThresholdFraction * (maxAbs != 0.0 ? maxAbs : 1.0);
  int minSamples =
      static_cast<int>(std::floor((durationThresholdMs / 1000.0) * rate));

  std::vector<std::pair<int, int>> chunks;
  bool inSilence = false;
  int silenceStart = 0;
  for (size_t i = 0; i < data.size(); ++i) {
    bool isLow = std::abs(data[i]) < threshold;
    if (isLow && !inSilence) {
      inSilence = true;
      silenceStart = i;
    } else if (!isLow && inSilence) {
      inSilence = false;
      if (i - silenceStart >= minSamples) {
        chunks.push_back({silenceStart, static_cast<int>(i)});
      }
    }
  }
  if (inSilence && n - silenceStart >= minSamples) {
    chunks.push_back({silenceStart, n});
  }
  return chunks;
}

static std::vector<std::pair<double, double>> downsampleSignal(
    const std::vector<double>& data, double originalRate, int dsK) {
  double signalDuration =
      (static_cast<double>(data.size()) / originalRate) * 1000.0;
  std::vector<double> downsampled = Decimate(data, dsK);
  for (auto& val : downsampled) {
    if (val < 0.0) val = 0.0;
  }
  size_t m = downsampled.size();
  std::vector<std::pair<double, double>> result(m);
  for (size_t i = 0; i < m; ++i) {
    double t =
        (signalDuration / static_cast<double>(m)) * static_cast<double>(i);
    result[i] = {t, downsampled[i]};
  }
  return result;
}

PreprocessResult PreprocessEnvelopes(const std::vector<double>& ampEnvelope,
                                     const std::vector<double>& freqEnvelope,
                                     double rate) {
  int medianFilterK = static_cast<int>(std::floor((rate * 0.01) / 2.0)) * 2 + 1;
  std::vector<double> ampFitted = Medfilt(ampEnvelope, medianFilterK);
  if (!ampFitted.empty()) {
    ampFitted.front() = 0.0;
    ampFitted.back() = 0.0;
  }
  std::vector<double> freqFitted = Medfilt(freqEnvelope, medianFilterK);

  int dsK = std::max(1, static_cast<int>(std::floor(rate / 1000.0)));
  auto ampFittedDownsampled = downsampleSignal(ampFitted, rate, dsK);
  auto freqFittedDownsampled = downsampleSignal(freqFitted, rate, dsK);

  auto chunks = ZeroOutLowAmplitudeChunks(ampEnvelope, rate, 0.01, 10.0);
  for (const auto& chunk : chunks) {
    double startTime = (chunk.first / rate) * 1000.0;
    double endTime = (chunk.second / rate) * 1000.0;
    for (size_t j = 0; j < ampFittedDownsampled.size(); ++j) {
      double t = ampFittedDownsampled[j].first;
      if (t >= startTime && t <= endTime) {
        ampFittedDownsampled[j].second = 0.0;
        freqFittedDownsampled[j].second = 0.0;
      }
    }
  }
  return {ampFittedDownsampled, freqFittedDownsampled};
}

std::vector<ControlPoint> ZeroAmplitudeAtZeroFrequency(
    const std::vector<ControlPoint>& controlPoints,
    const std::vector<std::pair<double, double>>& envelope) {
  std::vector<ControlPoint> newControlPoints;
  double maxTime = envelope.empty() ? 0.0 : envelope.back().first;
  for (const auto& p : controlPoints) {
    ControlPoint cp = p;
    if (cp.frequency.has_value() && cp.frequency.value() == 0.0) {
      cp.amplitude = 0.0;
    }
    if (!envelope.empty() && cp.time > maxTime + 20.0) {
      continue;
    }
    newControlPoints.push_back(cp);
  }
  return newControlPoints;
}

std::vector<ControlPoint> SetFirstLastPointAmpToZero(
    const std::vector<ControlPoint>& controlPoints, double ampToKeepRatio) {
  if (controlPoints.empty()) return {};
  std::vector<ControlPoint> points = controlPoints;
  double ampPeak = 0.0;
  for (const auto& p : points) {
    if (p.amplitude.value_or(0.0) > ampPeak) {
      ampPeak = p.amplitude.value_or(0.0);
    }
  }

  if (points.front().amplitude.value_or(0.0) >= ampToKeepRatio * ampPeak) {
    ControlPoint firstPointToAdd;
    firstPointToAdd.time = 0.0;
    firstPointToAdd.frequency = points.front().frequency;
    firstPointToAdd.amplitude = 0.0;
    firstPointToAdd.timeShift = 0.0;
    for (auto& p : points) {
      p.time += kMinDuration;
    }
    points.insert(points.begin(), firstPointToAdd);
  } else {
    points.front().amplitude = 0.0;
  }

  if (points.back().amplitude.value_or(0.0) >= ampToKeepRatio * ampPeak) {
    ControlPoint lastPointToAdd;
    lastPointToAdd.time = points.back().time + kMinDuration;
    lastPointToAdd.frequency = points.back().frequency;
    lastPointToAdd.amplitude = 0.0;
    lastPointToAdd.timeShift = 0.0;
    points.push_back(lastPointToAdd);
  } else {
    points.back().amplitude = 0.0;
  }
  return points;
}

void RejectInvalidWaveform(const std::vector<ControlPoint>& controlPoints,
                           double timeShiftThreshold,
                           double meanFreqThreshold) {
  double maxShift = 0.0;
  bool hasShift = false;
  double freqSum = 0.0;
  int freqCount = 0;
  for (const auto& p : controlPoints) {
    if (p.amplitude.has_value() && p.amplitude.value() != 0.0) {
      if (!hasShift || p.timeShift > maxShift) {
        maxShift = p.timeShift;
        hasShift = true;
      }
    }
    if (p.frequency.has_value() && p.frequency.value() != 0.0) {
      freqSum += p.frequency.value();
      freqCount++;
    }
  }
  if (hasShift && maxShift > timeShiftThreshold) {
    LOG(WARNING) << "max_time_shift " << maxShift << " > "
                 << timeShiftThreshold;
  }
  if (freqCount > 0 && (freqSum / freqCount) < meanFreqThreshold) {
    LOG(WARNING) << "mean_freq " << (freqSum / freqCount) << " < "
                 << meanFreqThreshold;
  }
}

void RejectInvalidBeatingWaveform(double beatingFreq) {
  double rejectionFreq = 1000.0 / (2.0 * kMinDuration);
  if (beatingFreq > rejectionFreq) {
    LOG(WARNING) << "beating_freq " << beatingFreq << " > " << rejectionFreq;
  }
}

double FreqToSharpness(double freq, const FreqProfileObject& freqProfile) {
  double freqLowerLimit = freqProfile.minFrequencyHz;
  double resFreq = freqProfile.resonantFrequencyHz;
  double freqUpperLimit = freqProfile.maxFrequencyHz;

  double f = freq;
  if (f < freqLowerLimit) f = freqLowerLimit;
  if (f > freqUpperLimit) f = freqUpperLimit;

  if (f <= resFreq) {
    double denom =
        (resFreq - freqLowerLimit) != 0.0 ? (resFreq - freqLowerLimit) : 1.0;
    return ((f - freqLowerLimit) / denom) * 0.7;
  } else {
    double denom =
        (freqUpperLimit - resFreq) != 0.0 ? (freqUpperLimit - resFreq) : 1.0;
    return ((f - resFreq) / denom) * 0.3 + 0.7;
  }
}

double SharpnessToFreq(double sharpness, const FreqProfileObject& freqProfile) {
  double freqLowerLimit = freqProfile.minFrequencyHz;
  double resFreq = freqProfile.resonantFrequencyHz;
  double freqUpperLimit = freqProfile.maxFrequencyHz;

  double s = std::max(0.0, std::min(1.0, sharpness));
  if (s <= 0.7) {
    return (s / 0.7) * (resFreq - freqLowerLimit) + freqLowerLimit;
  } else {
    return ((s - 0.7) / 0.3) * (freqUpperLimit - resFreq) + resFreq;
  }
}

std::vector<AdvancedPwlePoint> GenerateAdvancedPwle(
    const std::vector<ControlPoint>& controlPoints,
    const FreqProfileObject& freqProfile) {
  double maxAmp = 0.0;
  for (const auto& p : controlPoints) {
    if (p.amplitude.value_or(0.0) > maxAmp) {
      maxAmp = p.amplitude.value_or(0.0);
    }
  }
  maxAmp = std::min(maxAmp, kAmpUpperLimit);
  if (maxAmp == 0.0) {
    maxAmp = kAmpUpperLimit;
  }

  std::vector<AdvancedPwlePoint> pwlePoints;
  for (size_t i = 0; i < controlPoints.size(); ++i) {
    double pAmp = controlPoints[i].amplitude.value_or(0.0);
    double pFreq = controlPoints[i].frequency.value_or(0.0);
    double pTime = controlPoints[i].time;

    if (pAmp < kAmpLowerLimit) pAmp = kAmpLowerLimit;
    if (pAmp > kAmpUpperLimit) pAmp = kAmpUpperLimit;
    pAmp = pAmp / maxAmp;

    double pDuration = (i == 0) ? 0.0 : (pTime - controlPoints[i - 1].time);
    pwlePoints.push_back({pAmp, pFreq, std::round(pDuration)});
  }

  // Android PwleSegment.validate() requires strictly positive frequencies.
  // Forward-fill zero frequencies from the last positive frequency so
  // ramp-downs hold frequency constant, back-fill leading zeros from the first
  // positive frequency, and fall back to the profile's resonant frequency if
  // the entire waveform is silent. Skip index 0 (the unemitted t=0 anchor)
  // during forward-fill so boundary filter noise does not leak into leading
  // silence, then align index 0 with index 1.
  double fallbackFreq = (std::isfinite(freqProfile.resonantFrequencyHz) &&
                         freqProfile.resonantFrequencyHz > 0.0)
                            ? freqProfile.resonantFrequencyHz
                            : kPwleFreqProfile.resonantFrequencyHz;
  double lastPosFreq = 0.0;
  for (size_t i = 1; i < pwlePoints.size(); ++i) {
    if (std::isfinite(pwlePoints[i].frequency) &&
        pwlePoints[i].frequency > 0.0) {
      lastPosFreq = pwlePoints[i].frequency;
    } else if (lastPosFreq > 0.0) {
      pwlePoints[i].frequency = lastPosFreq;
    }
  }
  double nextPosFreq = fallbackFreq;
  for (size_t i = pwlePoints.size(); i-- > 1;) {
    if (std::isfinite(pwlePoints[i].frequency) &&
        pwlePoints[i].frequency > 0.0) {
      nextPosFreq = pwlePoints[i].frequency;
    } else {
      pwlePoints[i].frequency = nextPosFreq;
    }
  }
  if (!pwlePoints.empty()) {
    pwlePoints[0].frequency =
        pwlePoints.size() > 1 ? pwlePoints[1].frequency : fallbackFreq;
  }

  return pwlePoints;
}

std::vector<BasicPwlePoint> GenerateBasicPwle(
    const std::vector<ControlPoint>& controlPoints,
    const FreqProfileObject& freqProfile) {
  double maxAmp = 0.0;
  for (const auto& p : controlPoints) {
    if (p.amplitude.value_or(0.0) > maxAmp) {
      maxAmp = p.amplitude.value_or(0.0);
    }
  }
  maxAmp = std::min(maxAmp, kAmpUpperLimit);
  if (maxAmp == 0.0) {
    maxAmp = kAmpUpperLimit;
  }

  std::vector<BasicPwlePoint> pwlePoints;
  for (size_t i = 0; i < controlPoints.size(); ++i) {
    double pAmp = controlPoints[i].amplitude.value_or(0.0);
    double pFreq = controlPoints[i].frequency.value_or(0.0);
    double pTime = controlPoints[i].time;

    if (pAmp < kAmpLowerLimit) pAmp = kAmpLowerLimit;
    if (pAmp > kAmpUpperLimit) pAmp = kAmpUpperLimit;
    pAmp = pAmp / maxAmp;

    double pSharpness = FreqToSharpness(pFreq, freqProfile);
    double pDuration = (i == 0) ? 0.0 : (pTime - controlPoints[i - 1].time);
    pwlePoints.push_back({pAmp, pSharpness, std::round(pDuration)});
  }
  return pwlePoints;
}

struct EventItem {
  double time;
  std::string type;
  std::optional<BasicPwlePoint> basicPoint;
  std::optional<AdvancedPwlePoint> advPoint;
  double scale;
};

static std::string formatFloat(double val) {
  std::ostringstream ss;
  ss << std::setprecision(16) << val;
  std::string s = ss.str();
  if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
      s.find('E') == std::string::npos) {
    s += ".0";
  }
  return s;
}

static void addPwleXmlEvent(std::ostringstream& oss,
                            std::vector<EventItem> piece,
                            std::string_view pwleType, double startTime,
                            std::optional<double> maxEndTime = std::nullopt) {
  if (piece.size() <= 1) return;

  constexpr int kMinDurMs = static_cast<int>(kMinDuration);
  int startMs = static_cast<int>(startTime);
  int pieceDurationMs = 0;
  if (pwleType == "advanced_pwle") {
    for (size_t i = 1; i < piece.size(); ++i) {
      pieceDurationMs += static_cast<int>(piece[i].advPoint->duration);
    }
    if (piece.back().advPoint->amplitude != 0.0) {
      int pieceEndMs = startMs + pieceDurationMs;
      if (!maxEndTime.has_value() ||
          pieceEndMs + kMinDurMs <= static_cast<int>(*maxEndTime)) {
        EventItem endItem = piece.back();
        endItem.time = pieceEndMs + kMinDurMs;
        endItem.advPoint->amplitude = 0.0;
        endItem.advPoint->duration = kMinDuration;
        piece.push_back(endItem);
      } else if (piece.size() >= 3) {
        piece.back().advPoint->amplitude = 0.0;
      } else if (static_cast<int>(*maxEndTime) - startMs >= 2 * kMinDurMs) {
        int windowMs = static_cast<int>(*maxEndTime) - startMs;
        int halfDur = windowMs / 2;
        piece[1].advPoint->duration = halfDur;
        EventItem endItem = piece[1];
        endItem.time = startMs + windowMs;
        endItem.advPoint->amplitude = 0.0;
        endItem.advPoint->duration = windowMs - halfDur;
        piece.push_back(endItem);
      } else {
        return;
      }
    }
  } else {
    for (size_t i = 1; i < piece.size(); ++i) {
      pieceDurationMs += static_cast<int>(piece[i].basicPoint->duration);
    }
    if (piece.back().basicPoint->intensity != 0.0) {
      int pieceEndMs = startMs + pieceDurationMs;
      if (!maxEndTime.has_value() ||
          pieceEndMs + kMinDurMs <= static_cast<int>(*maxEndTime)) {
        EventItem endItem = piece.back();
        endItem.time = pieceEndMs + kMinDurMs;
        endItem.basicPoint->intensity = 0.0;
        endItem.basicPoint->duration = kMinDuration;
        piece.push_back(endItem);
      } else if (piece.size() >= 3) {
        piece.back().basicPoint->intensity = 0.0;
      } else if (static_cast<int>(*maxEndTime) - startMs >= 2 * kMinDurMs) {
        int windowMs = static_cast<int>(*maxEndTime) - startMs;
        int halfDur = windowMs / 2;
        piece[1].basicPoint->duration = halfDur;
        EventItem endItem = piece[1];
        endItem.time = startMs + windowMs;
        endItem.basicPoint->intensity = 0.0;
        endItem.basicPoint->duration = windowMs - halfDur;
        piece.push_back(endItem);
      } else {
        return;
      }
    }
  }

  oss << "    <event startTimeMillis=\"" << startMs << "\">\n";
  if (pwleType == "advanced_pwle") {
    double initFreq = piece[1].advPoint->frequency;
    oss << "      <advancedEnvelope initialFrequency=\""
        << formatFloat(initFreq) << "\">\n";
    for (size_t i = 1; i < piece.size(); ++i) {
      const auto& p = *piece[i].advPoint;
      oss << "        <controlPoint amplitude=\"" << formatFloat(p.amplitude)
          << "\" frequencyHz=\"" << formatFloat(p.frequency)
          << "\" durationMillis=\"" << static_cast<int>(p.duration) << "\"/>\n";
    }
    oss << "      </advancedEnvelope>\n";
  } else {
    double initSharpness = piece[1].basicPoint->sharpness;
    oss << "      <basicEnvelope initialSharpness=\""
        << formatFloat(initSharpness) << "\">\n";
    for (size_t i = 1; i < piece.size(); ++i) {
      const auto& p = *piece[i].basicPoint;
      oss << "        <controlPoint intensity=\"" << formatFloat(p.intensity)
          << "\" sharpness=\"" << formatFloat(p.sharpness)
          << "\" durationMillis=\"" << static_cast<int>(p.duration) << "\"/>\n";
    }
    oss << "      </basicEnvelope>\n";
  }
  oss << "    </event>\n";
}

std::string GenerateHapticsXml(
    const std::vector<std::variant<BasicPwlePoint, AdvancedPwlePoint>>& points,
    std::string_view pwleType, const std::string& outputPath,
    std::string_view xmlVersion,
    const std::vector<std::pair<double, double>>& presetInsertPoints) {
  std::vector<EventItem> events;
  double currTime = 0.0;
  for (const auto& ptVariant : points) {
    if (std::holds_alternative<BasicPwlePoint>(ptVariant)) {
      const auto& p = std::get<BasicPwlePoint>(ptVariant);
      currTime += p.duration;
      events.push_back({currTime, "pwle", p, std::nullopt, 0.0});
    } else {
      const auto& p = std::get<AdvancedPwlePoint>(ptVariant);
      currTime += p.duration;
      events.push_back({currTime, "pwle", std::nullopt, p, 0.0});
    }
  }

  for (const auto& [startTime, scale] : presetInsertPoints) {
    events.push_back(
        {startTime, "preset", std::nullopt, std::nullopt, scale});
  }

  std::sort(events.begin(), events.end(),
            [](const EventItem& a, const EventItem& b) {
              if (a.time != b.time) return a.time < b.time;
              return a.type == "preset" && b.type != "preset";
            });

  std::ostringstream oss;
  oss << "<?xml version=\"1.0\" ?>\n";
  oss << "<hapticPattern version=\"" << xmlVersion << "\">\n";
  oss << "  <hapticEffect>\n";

  std::vector<EventItem> currentPiece;
  double lastPwleTime = 0.0;

  for (const auto& ev : events) {
    if (ev.type == "preset") {
      if (!currentPiece.empty()) {
        addPwleXmlEvent(oss, currentPiece, pwleType, lastPwleTime, ev.time);
        currentPiece.clear();
      }
      oss << "    <event startTimeMillis=\"" << static_cast<int>(ev.time)
          << "\">\n";
      oss << "      <preset presetEnum=\"CLICK\" scale=\""
          << formatFloat(ev.scale) << "\"/>\n";
      oss << "    </event>\n";
    } else {
      if (currentPiece.empty()) {
        lastPwleTime = ev.time;
        EventItem startItem = ev;
        if (pwleType == "advanced_pwle") {
          startItem.advPoint->duration = 0.0;
        } else {
          startItem.basicPoint->duration = 0.0;
        }
        currentPiece.push_back(startItem);
      } else {
        currentPiece.push_back(ev);
      }
    }
  }

  if (!currentPiece.empty()) {
    addPwleXmlEvent(oss, currentPiece, pwleType, lastPwleTime);
  }

  oss << "  </hapticEffect>\n";
  oss << "</hapticPattern>\n";

  std::string xmlStr = oss.str();
  if (!outputPath.empty()) {
    std::ofstream out(outputPath);
    if (!out.is_open()) {
      LOG(ERROR) << "Failed to open output file: " << outputPath;
      return "";
    }
    out << xmlStr;
    out.close();
    LOG(INFO) << "Successfully wrote Haptics XML to " << outputPath;
  }
  return xmlStr;
}

namespace {
struct XmlAttr {
  std::string key;
  std::string val;
};

struct XmlTag {
  std::string name;
  bool is_closing = false;
  bool is_self_closing = false;
  std::vector<XmlAttr> attrs;

  std::optional<std::string> GetAttrStr(std::string_view key) const {
    for (const auto& a : attrs) {
      if (a.key == key) return a.val;
    }
    return std::nullopt;
  }

  double GetAttrDouble(std::string_view key, double default_val = 0.0) const {
    for (const auto& a : attrs) {
      if (a.key == key) {
        double v = default_val;
        if (absl::SimpleAtod(a.val, &v) && std::isfinite(v)) return v;
        return default_val;
      }
    }
    return default_val;
  }
};

std::vector<XmlTag> parseXmlTags(absl::string_view s) {
  std::vector<XmlTag> tags;
  size_t i = 0;
  while (i < s.size()) {
    size_t lt = s.find('<', i);
    if (lt == std::string::npos) break;
    if (s.compare(lt, 4, "<!--") == 0) {
      size_t end_comment = s.find("-->", lt + 4);
      if (end_comment == std::string::npos) break;
      i = end_comment + 3;
      continue;
    }
    if (s.compare(lt, 2, "<?") == 0) {
      size_t end_pi = s.find("?>", lt + 2);
      if (end_pi == std::string::npos) break;
      i = end_pi + 2;
      continue;
    }
    if (s.compare(lt, 2, "<!") == 0) {
      size_t gt = s.find('>', lt + 2);
      if (gt == std::string::npos) break;
      i = gt + 1;
      continue;
    }
    size_t gt = lt + 1;
    char quote = 0;
    while (gt < s.size()) {
      if (quote != 0) {
        if (s[gt] == quote) quote = 0;
      } else {
        if (s[gt] == '"' || s[gt] == '\'') {
          quote = s[gt];
        } else if (s[gt] == '>') {
          break;
        }
      }
      ++gt;
    }
    if (gt >= s.size()) break;

    XmlTag tag;
    size_t p = lt + 1;
    while (p < gt &&
           (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) {
      ++p;
    }
    if (p < gt && s[p] == '/') {
      tag.is_closing = true;
      ++p;
      while (p < gt &&
             (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) {
        ++p;
      }
    }
    size_t name_start = p;
    while (p < gt && s[p] != ' ' && s[p] != '\t' && s[p] != '\n' &&
           s[p] != '\r' && s[p] != '/') {
      ++p;
    }
    std::string raw_name(s.substr(name_start, p - name_start));
    size_t colon = raw_name.rfind(':');
    tag.name =
        (colon != std::string::npos) ? raw_name.substr(colon + 1) : raw_name;

    while (p < gt) {
      while (p < gt &&
             (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) {
        ++p;
      }
      if (p >= gt) break;
      if (s[p] == '/') {
        tag.is_self_closing = true;
        ++p;
        continue;
      }
      size_t k_start = p;
      while (p < gt && s[p] != '=' && s[p] != ' ' && s[p] != '\t' &&
             s[p] != '\n' && s[p] != '\r' && s[p] != '/') {
        ++p;
      }
      std::string key(s.substr(k_start, p - k_start));
      while (p < gt &&
             (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) {
        ++p;
      }
      std::string val;
      if (p < gt && s[p] == '=') {
        ++p;
        while (p < gt &&
               (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) {
          ++p;
        }
        if (p < gt && (s[p] == '"' || s[p] == '\'')) {
          char q = s[p++];
          size_t v_start = p;
          while (p < gt && s[p] != q) ++p;
          val = std::string(s.substr(v_start, p - v_start));
          if (p < gt && s[p] == q) ++p;
        } else {
          size_t v_start = p;
          while (p < gt && s[p] != ' ' && s[p] != '\t' && s[p] != '\n' &&
                 s[p] != '\r' && s[p] != '/') {
            ++p;
          }
          val = std::string(s.substr(v_start, p - v_start));
        }
      }
      if (!key.empty()) {
        tag.attrs.push_back({key, val});
      }
    }
    if (!tag.name.empty()) {
      tags.push_back(std::move(tag));
    }
    i = gt + 1;
  }
  return tags;
}
}  // namespace

bool ParseHapticsXml(const std::string& xmlPath,
                     std::vector<std::vector<ControlPoint>>* envelopes,
                     std::string* pwleType, std::vector<PresetEvent>* presets,
                     const FreqProfileObject& freqProfile) {
  std::ifstream in(xmlPath);
  if (!in.is_open()) return false;
  std::string content((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  in.close();

  auto tags = parseXmlTags(content);
  envelopes->clear();
  presets->clear();
  *pwleType = "";

  bool inEvent = false;
  double startTime = 0.0;
  double currTime = 0.0;
  std::string activeEnvType = "";
  std::vector<ControlPoint> currentEnv;

  for (const auto& tag : tags) {
    if (tag.name == "event") {
      if (tag.is_closing) {
        inEvent = false;
        activeEnvType = "";
        currentEnv.clear();
      } else if (!tag.is_self_closing) {
        inEvent = true;
        activeEnvType = "";
        currentEnv.clear();
        startTime = tag.GetAttrDouble("startTimeMillis", 0.0);
      }
    } else if (inEvent && tag.name == "basicEnvelope") {
      if (tag.is_closing) {
        if (activeEnvType == "basic") {
          envelopes->push_back(currentEnv);
          currentEnv.clear();
          activeEnvType = "";
        }
      } else {
        *pwleType = "basic_pwle";
        double initialSharpness = tag.GetAttrDouble("initialSharpness", 0.0);
        currentEnv.clear();
        ControlPoint initPt;
        initPt.time = startTime;
        initPt.amplitude = 0.0;
        initPt.frequency = SharpnessToFreq(initialSharpness, freqProfile);
        currentEnv.push_back(initPt);
        currTime = startTime;
        if (tag.is_self_closing) {
          envelopes->push_back(currentEnv);
          currentEnv.clear();
        } else {
          activeEnvType = "basic";
        }
      }
    } else if (inEvent && tag.name == "advancedEnvelope") {
      if (tag.is_closing) {
        if (activeEnvType == "advanced") {
          envelopes->push_back(currentEnv);
          currentEnv.clear();
          activeEnvType = "";
        }
      } else {
        *pwleType = "advanced_pwle";
        double initialFreq = tag.GetAttrDouble("initialFrequency", 0.0);
        currentEnv.clear();
        ControlPoint initPt;
        initPt.time = startTime;
        initPt.amplitude = 0.0;
        initPt.frequency = initialFreq;
        currentEnv.push_back(initPt);
        currTime = startTime;
        if (tag.is_self_closing) {
          envelopes->push_back(currentEnv);
          currentEnv.clear();
        } else {
          activeEnvType = "advanced";
        }
      }
    } else if (inEvent && !tag.is_closing && tag.name == "controlPoint") {
      double duration = tag.GetAttrDouble("durationMillis", 0.0);
      currTime += duration;
      if (activeEnvType == "basic") {
        double intensity = tag.GetAttrDouble("intensity", 0.0);
        double sharpness = tag.GetAttrDouble("sharpness", 0.0);
        ControlPoint cp;
        cp.time = currTime;
        cp.amplitude = intensity;
        cp.frequency = SharpnessToFreq(sharpness, freqProfile);
        currentEnv.push_back(cp);
      } else if (activeEnvType == "advanced") {
        double amplitude = tag.GetAttrDouble("amplitude", 0.0);
        double freq = tag.GetAttrDouble("frequencyHz", 0.0);
        ControlPoint cp;
        cp.time = currTime;
        cp.amplitude = amplitude;
        cp.frequency = freq;
        currentEnv.push_back(cp);
      }
    } else if (inEvent && !tag.is_closing && tag.name == "preset") {
      std::string presetEnum = tag.GetAttrStr("presetEnum").value_or("");
      double presetScale = tag.GetAttrDouble("scale", 1.0);
      presets->push_back({startTime, presetEnum, presetScale});
    }
  }

  std::sort(envelopes->begin(), envelopes->end(),
            [](const std::vector<ControlPoint>& a,
               const std::vector<ControlPoint>& b) {
              if (a.empty() != b.empty()) return a.empty();
              if (a.empty()) return false;
              return a[0].time < b[0].time;
            });

  return !envelopes->empty() || !presets->empty();
}

}  // namespace pcm2pwle
