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

// CandidatePinRewriter lets the user fix the position of candidates for each
// reading (segment key):
//   * pinned:  always shown at the top. At most one candidate per reading.
//   * demoted: always shown at the bottom. Several candidates per reading.
// Pinned and demoted candidates are marked with kPinnedMark / kDemotedMark in
// Candidate::suffix, which is displayed right after the candidate value in the
// candidate window and is not committed.
// The settings are stored in a text file in the user profile directory.

#ifndef MOZC_REWRITER_CANDIDATE_PIN_REWRITER_H_
#define MOZC_REWRITER_CANDIDATE_PIN_REWRITER_H_

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/strings/string_view.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"

namespace mozc {

class CandidatePinRewriter : public RewriterInterface {
 public:
  static constexpr absl::string_view kPinnedMark = "★";
  static constexpr absl::string_view kDemotedMark = "↓";

  // Loads the settings from "user://candidate_pin.tsv".
  CandidatePinRewriter();

  CandidatePinRewriter(const CandidatePinRewriter&) = delete;
  CandidatePinRewriter& operator=(const CandidatePinRewriter&) = delete;

  int capability(const ConversionRequest& request) const override {
    return RewriterInterface::CONVERSION;
  }

  bool Rewrite(const ConversionRequest& request,
               Segments* segments) const override;

  std::optional<int> ToggleCandidatePin(const ConversionRequest& request,
                                        converter::CandidatePinAction action,
                                        size_t segment_index,
                                        int candidate_index,
                                        Segments* segments) override;

  bool Reload() override;
  void Clear() override;

 private:
  struct Entry {
    // Empty if no candidate is pinned.
    std::string pinned;
    // In the order of demotion.
    std::vector<std::string> demoted;

    bool empty() const { return pinned.empty() && demoted.empty(); }
  };

  // Moves the pinned / demoted candidates of `segment` and updates the marks.
  // Returns true if `segment` is modified.
  bool ApplyToSegment(Segment* segment) const;

  void Load();
  void Save() const;

  const std::string filename_;
  // Keyed by the reading. Sorted to make the saved file deterministic.
  absl::btree_map<std::string, Entry> entries_;
};

}  // namespace mozc

#endif  // MOZC_REWRITER_CANDIDATE_PIN_REWRITER_H_
