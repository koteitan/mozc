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

#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "config/config_handler.h"
#include "converter/attribute.h"
#include "converter/candidate.h"
#include "converter/segments.h"
#include "protocol/config.pb.h"
#include "request/conversion_request.h"
#include "rewriter/rewriter_interface.h"
#include "testing/gmock.h"
#include "testing/gunit.h"
#include "testing/mozctest.h"

namespace mozc {
namespace {

using ::mozc::converter::CandidatePinAction;
using ::testing::ElementsAre;

constexpr CandidatePinAction kPin = CandidatePinAction::kTogglePin;
constexpr CandidatePinAction kDemote = CandidatePinAction::kToggleDemote;

Segments MakeSegments(absl::string_view key,
                      const std::vector<std::string>& values) {
  Segments segments;
  Segment* segment = segments.add_segment();
  segment->set_key(key);
  for (const std::string& value : values) {
    converter::Candidate* candidate = segment->add_candidate();
    candidate->key = std::string(key);
    candidate->content_key = std::string(key);
    candidate->value = value;
    candidate->content_value = value;
  }
  return segments;
}

// Returns the candidates as displayed in the candidate window.
std::vector<std::string> Display(const Segments& segments) {
  const Segment& segment = segments.conversion_segment(0);
  std::vector<std::string> result;
  for (size_t i = 0; i < segment.candidates_size(); ++i) {
    result.push_back(
        absl::StrCat(segment.candidate(i).value, segment.candidate(i).suffix));
  }
  return result;
}

class CandidatePinRewriterTest : public testing::TestWithTempUserProfile {
 protected:
  void SetUp() override { config::ConfigHandler::GetDefaultConfig(&config_); }

  ConversionRequest CreateRequest() const {
    return ConversionRequestBuilder().SetConfig(config_).Build();
  }

  // Runs Rewrite() on fresh segments, i.e. simulates the next conversion.
  std::vector<std::string> Convert(const CandidatePinRewriter& rewriter,
                                   absl::string_view key,
                                   const std::vector<std::string>& values) {
    Segments segments = MakeSegments(key, values);
    rewriter.Rewrite(CreateRequest(), &segments);
    return Display(segments);
  }

  config::Config config_;
};

TEST_F(CandidatePinRewriterTest, NoEntry) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強"});
  EXPECT_FALSE(rewriter.Rewrite(CreateRequest(), &segments));
  EXPECT_THAT(Display(segments), ElementsAre("今日", "京", "強"));
  EXPECT_EQ(rewriter.capability(CreateRequest()), RewriterInterface::CONVERSION);
}

TEST_F(CandidatePinRewriterTest, PinMovesCandidateToTop) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強"});
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments),
            0);
  EXPECT_THAT(Display(segments), ElementsAre("強★", "今日", "京"));

  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京", "強"}),
              ElementsAre("強★", "今日", "京"));
}

TEST_F(CandidatePinRewriterTest, PinTwiceUnpins) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強"});
  ASSERT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments),
            0);
  // The unpinned candidate stays at the current position until the next
  // conversion, but the mark is removed.
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 0, &segments),
            0);
  EXPECT_THAT(Display(segments), ElementsAre("強", "今日", "京"));

  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京", "強"}),
              ElementsAre("今日", "京", "強"));
}

TEST_F(CandidatePinRewriterTest, OnlyOnePinPerReading) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強"});
  ASSERT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments),
            0);
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments),
            0);
  EXPECT_THAT(Display(segments), ElementsAre("京★", "強", "今日"));

  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京", "強"}),
              ElementsAre("京★", "今日", "強"));
}

TEST_F(CandidatePinRewriterTest, DemoteMovesCandidatesToBottom) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強", "凶"});
  EXPECT_EQ(
      rewriter.ToggleCandidatePin(CreateRequest(), kDemote, 0, 0, &segments),
      3);
  EXPECT_THAT(Display(segments), ElementsAre("京", "強", "凶", "今日↓"));
  EXPECT_EQ(
      rewriter.ToggleCandidatePin(CreateRequest(), kDemote, 0, 0, &segments),
      3);
  EXPECT_THAT(Display(segments), ElementsAre("強", "凶", "今日↓", "京↓"));

  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京", "強", "凶"}),
              ElementsAre("強", "凶", "今日↓", "京↓"));
}

TEST_F(CandidatePinRewriterTest, DemoteTwiceUndemotes) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強"});
  ASSERT_EQ(
      rewriter.ToggleCandidatePin(CreateRequest(), kDemote, 0, 0, &segments),
      2);
  EXPECT_EQ(
      rewriter.ToggleCandidatePin(CreateRequest(), kDemote, 0, 2, &segments),
      2);
  EXPECT_THAT(Display(segments), ElementsAre("京", "強", "今日"));

  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京", "強"}),
              ElementsAre("今日", "京", "強"));
}

TEST_F(CandidatePinRewriterTest, PinAndDemoteAreExclusive) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強"});
  ASSERT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments),
            0);
  // Demoting the pinned candidate unpins it.
  EXPECT_EQ(
      rewriter.ToggleCandidatePin(CreateRequest(), kDemote, 0, 0, &segments),
      2);
  EXPECT_THAT(Display(segments), ElementsAre("今日", "強", "京↓"));
  // Pinning the demoted candidate undemotes it.
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments),
            0);
  EXPECT_THAT(Display(segments), ElementsAre("京★", "今日", "強"));
}

TEST_F(CandidatePinRewriterTest, PinAndDemoteTogether) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京", "強", "凶"});
  ASSERT_TRUE(
      rewriter.ToggleCandidatePin(CreateRequest(), kDemote, 0, 0, &segments)
          .has_value());
  ASSERT_TRUE(
      rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments)
          .has_value());
  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京", "強", "凶"}),
              ElementsAre("凶★", "京", "強", "今日↓"));
}

TEST_F(CandidatePinRewriterTest, OtherReadingIsNotAffected) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京"});
  ASSERT_TRUE(
      rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments)
          .has_value());
  EXPECT_THAT(Convert(rewriter, "きょうと", {"京都", "京"}),
              ElementsAre("京都", "京"));
}

TEST_F(CandidatePinRewriterTest, MissingCandidateIsIgnored) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京"});
  ASSERT_TRUE(
      rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments)
          .has_value());
  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "強"}),
              ElementsAre("今日", "強"));
}

TEST_F(CandidatePinRewriterTest, SettingsArePersistent) {
  {
    CandidatePinRewriter rewriter;
    Segments segments = MakeSegments("きょう", {"今日", "京", "強"});
    ASSERT_TRUE(
        rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments)
            .has_value());
    ASSERT_TRUE(
        rewriter.ToggleCandidatePin(CreateRequest(), kDemote, 0, 1, &segments)
            .has_value());
  }
  CandidatePinRewriter rewriter;
  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京", "強"}),
              ElementsAre("強★", "京", "今日↓"));
}

TEST_F(CandidatePinRewriterTest, Clear) {
  {
    CandidatePinRewriter rewriter;
    Segments segments = MakeSegments("きょう", {"今日", "京"});
    ASSERT_TRUE(
        rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments)
            .has_value());
    rewriter.Clear();
    EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京"}),
                ElementsAre("今日", "京"));
  }
  CandidatePinRewriter rewriter;
  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京"}),
              ElementsAre("今日", "京"));
}

TEST_F(CandidatePinRewriterTest, Incognito) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京"});
  ASSERT_TRUE(
      rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments)
          .has_value());

  config_.set_incognito_mode(true);
  Segments segments2 = MakeSegments("きょう", {"今日", "京"});
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 0, &segments2),
            std::nullopt);
  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京"}),
              ElementsAre("今日", "京"));
}

TEST_F(CandidatePinRewriterTest, HistoryLearningLevel) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京"});
  ASSERT_TRUE(
      rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments)
          .has_value());

  // The settings are used but not updated.
  config_.set_history_learning_level(config::Config::READ_ONLY);
  Segments segments2 = MakeSegments("きょう", {"今日", "京"});
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 0, &segments2),
            std::nullopt);
  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京"}),
              ElementsAre("京★", "今日"));

  // The settings are not used.
  config_.set_history_learning_level(config::Config::NO_HISTORY);
  EXPECT_THAT(Convert(rewriter, "きょう", {"今日", "京"}),
              ElementsAre("今日", "京"));
}

TEST_F(CandidatePinRewriterTest, InvalidCandidate) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京"});
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 2, &segments),
            std::nullopt);
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, -1, &segments),
            std::nullopt);
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 1, 0, &segments),
            std::nullopt);

  segments.mutable_conversion_segment(0)->mutable_candidate(1)->attributes |=
      converter::Attribute::COMMAND_CANDIDATE;
  EXPECT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments),
            std::nullopt);

  Segments tab_segments = MakeSegments("きょう", {"今日", "京\t都"});
  EXPECT_EQ(
      rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &tab_segments),
      std::nullopt);
}

TEST_F(CandidatePinRewriterTest, KeepsExistingSuffix) {
  CandidatePinRewriter rewriter;
  Segments segments = MakeSegments("きょう", {"今日", "京"});
  segments.mutable_conversion_segment(0)->mutable_candidate(1)->suffix = "*";
  ASSERT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 1, &segments),
            0);
  EXPECT_THAT(Display(segments), ElementsAre("京*★", "今日"));
  ASSERT_EQ(rewriter.ToggleCandidatePin(CreateRequest(), kPin, 0, 0, &segments),
            0);
  EXPECT_THAT(Display(segments), ElementsAre("京*", "今日"));
}

}  // namespace
}  // namespace mozc
