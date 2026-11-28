// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "rewriter/candidate_pin_rewriter.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/string_view.h"
#include "base/config_file_stream.h"
#include "base/file_util.h"
#include "base/vlog.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"

namespace mozc {
namespace {

constexpr char kFileName[] = "user://candidate_pin.tsv";
constexpr absl::string_view kPinnedType = "pin";
constexpr absl::string_view kDemotedType = "demote";

// The file format is "<type>\t<reading>\t<value>\n", so these characters
// cannot be stored.
bool HasSeparator(absl::string_view text) {
  return absl::StrContains(text, '\t') || absl::StrContains(text, '\n') ||
         absl::StrContains(text, '\r');
}

bool IsPinnable(absl::string_view key, const converter::Candidate& candidate) {
  if (key.empty() || candidate.value.empty()) {
    return false;
  }
  if (candidate.attributes & converter::Attribute::COMMAND_CANDIDATE) {
    return false;
  }
  return !HasSeparator(key) && !HasSeparator(candidate.value);
}

void RemoveMark(converter::Candidate* candidate) {
  for (absl::string_view mark : {CandidatePinRewriter::kPinnedMark,
                                 CandidatePinRewriter::kDemotedMark}) {
    if (absl::EndsWith(candidate->suffix, mark)) {
      candidate->suffix.resize(candidate->suffix.size() - mark.size());
      return;
    }
  }
}

bool Contains(const std::vector<std::string>& values, absl::string_view value) {
  return absl::c_find(values, value) != values.end();
}

}  // namespace

CandidatePinRewriter::CandidatePinRewriter()
    : filename_(ConfigFileStream::GetFileName(kFileName)) {
  Load();
}

bool CandidatePinRewriter::Rewrite(const ConversionRequest& request,
                                   Segments* segments) const {
  if (entries_.empty()) {
    return false;
  }
  // Follows the policy of UserSegmentHistoryRewriter.
  if (request.incognito_mode() ||
      !request.options().enable_user_history_for_conversion ||
      request.options().used_in_predictor_realtime_conversion ||
      request.config().history_learning_level() == config::Config::NO_HISTORY) {
    return false;
  }

  bool modified = false;
  for (Segment& segment : segments->conversion_segments()) {
    modified |= ApplyToSegment(&segment);
  }
  return modified;
}

std::optional<int> CandidatePinRewriter::ToggleCandidatePin(
    const ConversionRequest& request, converter::CandidatePinAction action,
    size_t segment_index, int candidate_index, Segments* segments) {
  // The setting is persistent, so it is not changed when the user history is
  // not supposed to be updated.
  if (request.incognito_mode() || request.config().history_learning_level() !=
                                      config::Config::DEFAULT_HISTORY) {
    return std::nullopt;
  }
  if (segment_index >= segments->segments_size()) {
    return std::nullopt;
  }
  Segment* segment = segments->mutable_segment(segment_index);
  if (candidate_index < 0 ||
      candidate_index >= static_cast<int>(segment->candidates_size())) {
    return std::nullopt;
  }
  const std::string key(segment->key());
  const std::string value = segment->candidate(candidate_index).value;
  if (!IsPinnable(key, segment->candidate(candidate_index))) {
    return std::nullopt;
  }

  Entry& entry = entries_[key];
  switch (action) {
    case converter::CandidatePinAction::kTogglePin:
      if (entry.pinned == value) {
        entry.pinned.clear();
      } else {
        entry.pinned = value;
        std::erase(entry.demoted, value);
      }
      break;
    case converter::CandidatePinAction::kToggleDemote:
      if (Contains(entry.demoted, value)) {
        std::erase(entry.demoted, value);
      } else {
        entry.demoted.push_back(value);
        if (entry.pinned == value) {
          entry.pinned.clear();
        }
      }
      break;
  }
  if (entry.empty()) {
    entries_.erase(key);
  }
  Save();

  // Reflects the change only to the target segment. The other segments are
  // kept as they are because their candidate(0) may have been selected by the
  // user already. The change is applied to them in the next conversion.
  ApplyToSegment(segment);
  for (size_t i = 0; i < segment->candidates_size(); ++i) {
    if (segment->candidate(i).value == value) {
      return static_cast<int>(i);
    }
  }
  return candidate_index;
}

bool CandidatePinRewriter::ApplyToSegment(Segment* segment) const {
  bool modified = false;
  // The segment may have been rewritten already (e.g. by ToggleCandidatePin),
  // so the marks are recomputed from scratch.
  for (size_t i = 0; i < segment->candidates_size(); ++i) {
    converter::Candidate* candidate = segment->mutable_candidate(i);
    const size_t suffix_size = candidate->suffix.size();
    RemoveMark(candidate);
    modified |= (candidate->suffix.size() != suffix_size);
  }

  const auto it = entries_.find(segment->key());
  if (it == entries_.end()) {
    return modified;
  }
  const Entry& entry = it->second;

  // Moves the demoted candidates to the bottom in the order of demotion, so
  // that the result does not depend on the current order of the candidates.
  // The candidates in [bottom, candidates_size()) have already been moved.
  size_t bottom = segment->candidates_size();
  for (const std::string& value : entry.demoted) {
    for (size_t i = 0; i < bottom;) {
      converter::Candidate* candidate = segment->mutable_candidate(i);
      if (!IsPinnable(segment->key(), *candidate) ||
          candidate->value != value) {
        ++i;
        continue;
      }
      absl::StrAppend(&candidate->suffix, kDemotedMark);
      segment->move_candidate(static_cast<int>(i),
                              static_cast<int>(segment->candidates_size()) - 1);
      --bottom;
      modified = true;
    }
  }

  // Moves the pinned candidate to the top.
  if (!entry.pinned.empty()) {
    for (size_t i = 0; i < segment->candidates_size(); ++i) {
      converter::Candidate* candidate = segment->mutable_candidate(i);
      if (!IsPinnable(segment->key(), *candidate) ||
          candidate->value != entry.pinned) {
        continue;
      }
      absl::StrAppend(&candidate->suffix, kPinnedMark);
      segment->move_candidate(static_cast<int>(i), 0);
      modified = true;
      break;
    }
  }
  return modified;
}

bool CandidatePinRewriter::Reload() {
  Load();
  return true;
}

void CandidatePinRewriter::Clear() {
  entries_.clear();
  if (filename_.empty()) {
    return;
  }
  if (absl::Status s = FileUtil::UnlinkIfExists(filename_); !s.ok()) {
    LOG(ERROR) << "Cannot remove " << filename_ << ": " << s;
  }
}

void CandidatePinRewriter::Load() {
  entries_.clear();
  if (filename_.empty()) {
    return;
  }
  absl::StatusOr<std::string> contents = FileUtil::GetContents(filename_);
  if (!contents.ok()) {
    MOZC_VLOG(1) << "Cannot read " << filename_ << ": " << contents.status();
    return;
  }
  for (absl::string_view line :
       absl::StrSplit(*contents, absl::ByAnyChar("\r\n"), absl::SkipEmpty())) {
    const std::vector<absl::string_view> fields = absl::StrSplit(line, '\t');
    if (fields.size() != 3 || fields[1].empty() || fields[2].empty()) {
      LOG(WARNING) << "Invalid line in " << filename_ << ": " << line;
      continue;
    }
    const absl::string_view type = fields[0];
    const std::string key(fields[1]);
    const absl::string_view value = fields[2];
    if (type == kPinnedType) {
      Entry& entry = entries_[key];
      entry.pinned = std::string(value);
      std::erase(entry.demoted, value);
    } else if (type == kDemotedType) {
      Entry& entry = entries_[key];
      if (entry.pinned != value && !Contains(entry.demoted, value)) {
        entry.demoted.emplace_back(value);
      }
    } else {
      LOG(WARNING) << "Unknown type in " << filename_ << ": " << line;
    }
  }
}

void CandidatePinRewriter::Save() const {
  if (filename_.empty()) {
    return;
  }
  std::string contents;
  for (const auto& [key, entry] : entries_) {
    if (!entry.pinned.empty()) {
      absl::StrAppend(&contents, kPinnedType, "\t", key, "\t", entry.pinned,
                      "\n");
    }
    for (const std::string& value : entry.demoted) {
      absl::StrAppend(&contents, kDemotedType, "\t", key, "\t", value, "\n");
    }
  }
  const std::string tmp_filename = absl::StrCat(filename_, ".tmp");
  if (absl::Status s = FileUtil::SetContents(tmp_filename, contents);
      !s.ok()) {
    LOG(ERROR) << "Cannot write " << tmp_filename << ": " << s;
    return;
  }
  if (absl::Status s = FileUtil::AtomicRename(tmp_filename, filename_);
      !s.ok()) {
    LOG(ERROR) << "Cannot rename " << tmp_filename << " to " << filename_
               << ": " << s;
  }
}

}  // namespace mozc
