#include "cea_caption.h"

#include "subtitle.h"
#include "vobsub.h"

#include <array>
#include "pgs.h"
#include "test/gtest.h"
namespace ave::media {
namespace {
TEST(SubtitleTimelineTest, ResolveOverlapsAndSeekAcrossStart) {
  auto track = ParseSubRip(
      "\xef\xbb\xbf"
      "1\r\n00:00:01,000 --> "
      "00:00:04,000\r\nA\r\nline\r\n\r\n2\r\n00:00:03,000 --> "
      "00:00:06,000\r\nB\r\n");
  ASSERT_TRUE(track);
  EXPECT_EQ(track->At(0).next_us, 1000000);
  EXPECT_EQ(track->At(1000000).cues.size(), 1U);
  auto overlap = track->At(3500000);
  ASSERT_EQ(overlap.cues.size(), 2U);
  EXPECT_EQ(std::get<std::string>(overlap.cues[0]->content), "A\nline");
  EXPECT_EQ(overlap.next_us, 4000000);
  EXPECT_EQ(track->At(4000000).cues.size(), 1U);
  EXPECT_TRUE(track->At(6000000).cues.empty());
  EXPECT_EQ(track->At(3100000).cues, overlap.cues);
}
TEST(SubtitleTimelineTest, ReadsUtf16SubRip) {
  std::string input = "\xff\xfe";
  for (const char c :
       std::string_view("1\r\n00:00:00,000 --> 00:00:01,000\r\n")) {
    input += c;
    input += '\0';
  }
  input.append("\x2d\x4e\x3d\xd8\x00\xde", 6);  // U+4E2D U+1F600.
  const auto timeline = ParseSubRip(input);
  ASSERT_TRUE(timeline);
  const auto snapshot = timeline->At(0);
  ASSERT_EQ(snapshot.cues.size(), 1U);
  EXPECT_EQ(std::get<std::string>(snapshot.cues.front()->content),
            "\xe4\xb8\xad\xf0\x9f\x98\x80");
  input.pop_back();
  EXPECT_FALSE(ParseSubRip(input));
}

TEST(SubtitleTimelineTest, RejectsMalformedInput) {
  EXPECT_FALSE(ParseSubRip("1\n00:65:30,100 --> 00:66:00,000\nbad\n"));
  EXPECT_FALSE(ParseSubRip("00:00:00,000 --> 00:00:00,001\n\xff"));
  EXPECT_FALSE(ParseSubRip("00:00:02,000 --> 00:00:01,000\na"));
}
TEST(SubtitleTimelineTest, ReplacementsClearAndRestoreOnRewind) {
  SubtitleTimeline timeline;
  auto cue =
      std::make_shared<SubtitleCue>(SubtitleCue{.content = "A", .layout = {}});
  timeline.Replace(10, {cue});
  timeline.Replace(20, {});
  EXPECT_TRUE(timeline.At(21).cues.empty());
  EXPECT_EQ(timeline.At(15).cues, SubtitleCues{cue});
}
TEST(SubtitlePgsTest, RestoresMultiObjectEpochAndExplicitClear) {
  std::string sup;
  auto segment = [&](int seconds, uint8_t type,
                     std::initializer_list<uint8_t> data) {
    sup += "PG";
    uint32_t pts = seconds * 90000;
    for (int shift : {24, 16, 8, 0}) {
      sup.push_back(static_cast<char>(pts >> shift));
    }
    sup.append(4, '\0');
    sup.push_back(static_cast<char>(type));
    sup.push_back(0);
    sup.push_back(static_cast<char>(data.size()));
    for (auto v : data) {
      sup.push_back(static_cast<char>(v));
    }
  };
  // One two-pixel object referenced twice, at (4,5) and (12,8).
  segment(1, 0x16, {0, 32, 0, 16, 0, 0, 1, 0x80, 0, 0, 2,  0, 1, 0,
                    0, 0,  4, 0,  5, 0, 1, 0,    0, 0, 12, 0, 8});
  segment(1, 0x14, {0, 0, 1, 235, 128, 128, 128});
  segment(1, 0x15, {0, 1, 0, 0xc0, 0, 0, 8, 0, 2, 0, 1, 1, 1, 0, 0});
  segment(1, 0x80, {});
  segment(3, 0x16, {0, 32, 0, 16, 0, 0, 2, 0, 0, 0, 0});
  segment(3, 0x80, {});
  auto track = PgsSource::Open(sup);
  ASSERT_TRUE(track);
  EXPECT_EQ(track->DisplayAt(999999), -1);
  auto clear = track->Decode(track->DisplayAt(3100000));
  ASSERT_TRUE(clear);
  EXPECT_TRUE(clear->empty());
  auto visible = track->Decode(track->DisplayAt(2000000));
  ASSERT_TRUE(visible);
  ASSERT_EQ(visible->size(), 2U);
  EXPECT_EQ(track->Next(1000000), 3000000);
  EXPECT_FLOAT_EQ((*visible)[0]->layout->x, 4.F / 32);
  EXPECT_FLOAT_EQ((*visible)[1]->layout->y, 8.F / 16);
  const auto& image = std::get<SubtitleBitmap>((*visible)[0]->content);
  EXPECT_EQ(image.width, 2);
  ASSERT_EQ(image.pixels.size(), 8U);
  EXPECT_EQ(image.pixels[3], 128);
  EXPECT_GT(image.pixels[0], 240);
  sup.pop_back();
  EXPECT_FALSE(PgsSource::Open(sup));
}
TEST(SubtitlePgsTest, PublishesSplitDisplayAtCompositionTime) {
  PgsSource source;
  constexpr std::array<uint8_t, 14> composition{0x16, 0, 11, 0,    32, 0, 16,
                                                0,    0, 1,  0x80, 0,  0, 0};
  constexpr std::array<uint8_t, 3> end{0x80, 0, 0};
  EXPECT_FALSE(source.AddPacket(1000, composition));
  EXPECT_EQ(source.DisplayAt(2000), -1);
  EXPECT_TRUE(source.AddPacket(1500, end));
  EXPECT_EQ(source.DisplayAt(1000), 1000);
  const auto cues = source.Decode(1000);
  ASSERT_TRUE(cues);
  EXPECT_TRUE(cues->empty());
}
TEST(SubtitleStyleTest, MarkupRetainsUtf16SpanOffsets) {
  const auto timeline = ParseSubRip(
      "1\n00:00:00,000 --> 00:00:02,000\n🙂<b>Bold</b> <font "
      "color=red>red</font>\n");
  ASSERT_TRUE(timeline);
  const auto snapshot = timeline->At(1000);
  ASSERT_EQ(snapshot.cues.size(), 1U);
  const auto& cue = *snapshot.cues.front();
  EXPECT_EQ(std::get<std::string>(cue.content), "🙂Bold red");
  ASSERT_EQ(cue.styles.size(), 2U);
  EXPECT_EQ(cue.styles[1].start, 2U);
  EXPECT_EQ(cue.styles[1].end, 6U);
  EXPECT_EQ(cue.styles[1].flags, kSubtitleBold);
  EXPECT_EQ(cue.styles[0].foreground, 0xffff0000U);
}

TEST(SubtitleStyleTest, ReadsTtmlNamedStylesAndInlineOverrides) {
  SubtitleTimeline timeline;
  ASSERT_TRUE(AddTtml(
      timeline,
      R"(<tt><head><styling><style id="base" fontWeight="bold" color="yellow"/>
         </styling></head><body style="base"><p begin="0s" end="2s">
         A<span fontWeight="normal" textDecoration="underline">B</span>
         </p></body></tt>)"));
  const auto snapshot = timeline.At(1000);
  ASSERT_EQ(snapshot.cues.size(), 1U);
  const auto& styles = snapshot.cues.front()->styles;
  ASSERT_EQ(styles.size(), 2U);
  EXPECT_EQ(styles[0].flags, kSubtitleBold);
  EXPECT_EQ(styles[1].flags, kSubtitleUnderline);
  EXPECT_EQ(styles[1].foreground, 0xffffff00U);
}

TEST(CeaCaptionTest, ExtractsOnlyValidA53Triplets) {
  constexpr std::array<uint8_t, 24> kSei{
      0,   0, 1,    6,    4,    17,   0xb5, 0,    0x31, 'G',  'A',  '9',
      '4', 3, 0x42, 0xff, 0xfc, 0x94, 0x20, 0xf9, 0x80, 0x80, 0xff, 0x80};
  EXPECT_EQ(ExtractCeaCaptions(kSei, CodecId::AVE_CODEC_ID_H264),
            (std::vector<uint8_t>{0xfc, 0x94, 0x20}));
  EXPECT_TRUE(
      ExtractCeaCaptions(std::span(kSei).first(19), CodecId::AVE_CODEC_ID_H264)
          .empty());
}

TEST(CeaCaptionTest, ExtractsLengthPrefixedHevcSei) {
  constexpr std::array<uint8_t, 21> kSample{
      0,   0,   0,   17,  0x4e, 1,    4,    13,   0xb5, 0,   0x31,
      'G', 'A', '9', '4', 3,    0x41, 0xff, 0xfc, 0x94, 0x20};
  EXPECT_EQ(ExtractCeaCaptions(kSample, CodecId::AVE_CODEC_ID_HEVC, 4),
            (std::vector<uint8_t>{0xfc, 0x94, 0x20}));
  EXPECT_TRUE(ExtractCeaCaptions(std::span(kSample).first(20),
                                 CodecId::AVE_CODEC_ID_HEVC, 4)
                  .empty());
}

TEST(CeaCaptionTest, PopOnAndClearOnSelected608Channel) {
  CeaCaption caption(false, 1);
  constexpr std::array<uint8_t, 9> kPopOn{0xfc, 0x94, 0x20, 0xfc, 0xc8,
                                          0xe9, 0xfc, 0x94, 0x2f};
  EXPECT_FALSE(caption.AddPacket(0, std::span(kPopOn).first(6)));
  ASSERT_TRUE(caption.AddPacket(1000, std::span(kPopOn).last(3)));
  EXPECT_TRUE(caption.At(999).cues.empty());
  const auto screen = caption.At(1000);
  ASSERT_EQ(screen.cues.size(), 1U);
  EXPECT_EQ(std::get<std::string>(screen.cues[0]->content), "Hi");
  constexpr std::array<uint8_t, 6> kRepeatedEoc{0xfc, 0x80, 0x80,
                                                0xfc, 0x94, 0x2f};
  EXPECT_FALSE(caption.AddPacket(1500, kRepeatedEoc));
  EXPECT_EQ(caption.At(1500).cues.size(), 1U);
  constexpr std::array<uint8_t, 3> kErase{0xfc, 0x94, 0x2c};
  EXPECT_TRUE(caption.AddPacket(2000, kErase));
  EXPECT_TRUE(caption.At(2000).cues.empty());
}

TEST(CeaCaptionTest, DiscoversAllServicesInACompleteDtvccPacket) {
  CeaServiceProbe probe;
  const std::array<uint8_t, 3> start{0xff, 4, 0x21};
  const std::array<uint8_t, 9> data{0xfe, 'a', 0xe1, 0xfe, 9, 'b', 0xfe, 0, 0};
  EXPECT_TRUE(probe.Parse(start).empty());
  EXPECT_EQ(probe.Parse(data),
            (std::vector<CeaService>{{.digital = true, .number = 1},
                                     {.digital = true, .number = 9}}));
  EXPECT_TRUE(probe.Parse(start).empty());
  probe.ResetPacket();
  EXPECT_TRUE(probe.Parse(data).empty());
  EXPECT_TRUE(probe.Parse(start).empty());
  EXPECT_TRUE(probe.Parse(data).empty());
}

TEST(CeaCaptionTest, Reassembles708PacketAndFiltersService) {
  constexpr std::array<uint8_t, 18> kText{0xff, 6,  0x2a, 0xfe, 0x98, 0x20,
                                          0xfe, 40, 100,  0xfe, 0x01, 20,
                                          0xfe, 0,  'O',  0xfe, 'K',  0};
  CeaCaption caption(true, 1);
  CeaCaption other(true, 2);
  EXPECT_FALSE(caption.AddPacket(1000, std::span(kText).first(6)));
  EXPECT_TRUE(caption.At(1000).cues.empty());
  ASSERT_TRUE(caption.AddPacket(2000, std::span(kText).subspan(6)));
  EXPECT_FALSE(other.AddPacket(2000, kText));
  const auto window = caption.At(2000);
  ASSERT_EQ(window.cues.size(), 1U);
  EXPECT_EQ(std::get<std::string>(window.cues[0]->content), "OK");
  constexpr std::array<uint8_t, 6> kHide{0xff, 0x42, 0x22, 0xfe, 0x8a, 1};
  EXPECT_TRUE(caption.AddPacket(3000, kHide));
  EXPECT_TRUE(caption.At(3000).cues.empty());
}

TEST(CeaCaptionTest, Delays708TextAndAppliesPenStyles) {
  constexpr std::array<uint8_t, 24> kCommands{
      0xff, 8, 0x2d, 0xfe, 0x98, 0x20, 0xfe, 40,   100, 0xfe, 0x01, 20,
      0xfe, 0, 0x90, 0xfe, 0,    0xc0, 0xfe, 0x8d, 5,   0xfe, 'X',  0};
  CeaCaption caption(true, 1);
  ASSERT_TRUE(caption.AddPacket(1000, kCommands));
  const auto pending = caption.At(500'999);
  EXPECT_TRUE(pending.cues.empty());
  EXPECT_EQ(pending.next_us, 501'000);
  const auto visible = caption.At(501'000);
  ASSERT_EQ(visible.cues.size(), 1U);
  ASSERT_EQ(visible.cues.front()->styles.size(), 1U);
  EXPECT_EQ(visible.cues.front()->styles.front().flags,
            kSubtitleItalic | kSubtitleUnderline);
}

TEST(SubtitleTimelineTest, ReadsWebVttCueIdsAndPlainText) {
  const auto timeline = ParseWebVtt(
      "WEBVTT\r\n\r\nNOTE ignored\r\nmetadata\r\n\r\n"
      "STYLE\r\n::cue { color: white }\r\n\r\n"
      "cue-1\r\n00:01.000 --> 00:02.000 line:80%\r\n"
      "<v Speaker>Hi &amp; &lt;bye&gt;</v>\r\nnext line\r\n");
  ASSERT_TRUE(timeline);
  EXPECT_TRUE(timeline->At(999999).cues.empty());
  const auto snapshot = timeline->At(1000000);
  ASSERT_EQ(snapshot.cues.size(), 1U);
  EXPECT_EQ(std::get<std::string>(snapshot.cues.front()->content),
            "Hi & <bye>\nnext line");
  const auto& layout = snapshot.cues.front()->layout;
  ASSERT_TRUE(layout);
  EXPECT_FLOAT_EQ(layout->y, 0.8F);
  EXPECT_EQ(layout->vertical, SubtitleLayout::Anchor::kStart);
  EXPECT_TRUE(timeline->At(2000000).cues.empty());
}
TEST(SubtitleTimelineTest, MapsWebVttCueTimesAndDeduplicatesAcrossSegments) {
  constexpr std::string_view kSegment =
      "WEBVTT\r\nX-TIMESTAMP-MAP=LOCAL:00:00:02.000,MPEGTS:900000\r\n\r\n"
      "00:01.000 --> 00:04.000\r\nSpanning caption\r\n";
  const auto map = ReadWebVttTimestampMap(kSegment);
  ASSERT_TRUE(map);
  EXPECT_EQ(map->local_us, 2'000'000);
  EXPECT_EQ(map->transport_us, 10'000'000);
  constexpr int64_t kOffsetUs = 8'000'000;
  SubtitleTimeline timeline;
  ASSERT_TRUE(AddWebVtt(timeline, kSegment, kOffsetUs));
  AddWebVtt(timeline, kSegment, kOffsetUs);
  EXPECT_TRUE(timeline.At(8'999'999).cues.empty());
  EXPECT_EQ(timeline.At(9'000'000).cues.size(), 1U);
  EXPECT_EQ(timeline.At(11'999'999).cues.size(), 1U);
  EXPECT_TRUE(timeline.At(12'000'000).cues.empty());
}

TEST(SubtitleTimelineTest, TtmlOffsetsDocumentAndClipsToSample) {
  SubtitleTimeline timeline;
  ASSERT_TRUE(AddTtml(
      timeline,
      R"xml(<tt><body><p begin="10s" end="12s">Shifted</p></body></tt>)xml",
      2'000'000, 3'500'000, -8'000'000));
  EXPECT_TRUE(timeline.At(1'999'999).cues.empty());
  EXPECT_EQ(timeline.At(2'000'000).cues.size(), 1U);
  EXPECT_TRUE(timeline.At(3'500'000).cues.empty());
}

TEST(SubtitleVobSubTest, DecodesInterlacedFieldsAndStopsOnSpuTime) {
  auto source = VobSub::Open(
      "size: 720x480\n"
      "palette: 000000,ff0000,00ff00,0000ff,000000,000000,000000,000000,"
      "000000,000000,000000,000000,000000,000000,000000,000000\n");
  ASSERT_TRUE(source);
  constexpr std::array<uint8_t, 36> packet{
      0,    36,   0, 6,    0x90, 0xa0, 0, 0,  0, 30, 1, 3,
      0x32, 0x10, 4, 0xff, 0xf0, 5,    0, 0,  1, 0,  0, 1,
      6,    0,    4, 0,    5,    0xff, 0, 88, 0, 30, 2, 0xff};
  EXPECT_FALSE(source->AddPacket(std::span(packet).first(35), 1000000, 0));
  ASSERT_TRUE(source->AddPacket(packet, 1000000, 0));
  const auto snapshot = source->At(1250000);
  ASSERT_EQ(snapshot.cues.size(), 1U);
  EXPECT_EQ(snapshot.next_us, 2001244);
  const auto& bitmap = std::get<SubtitleBitmap>(snapshot.cues.front()->content);
  ASSERT_EQ(bitmap.height, 2);
  EXPECT_EQ(bitmap.pixels,
            (std::vector<uint8_t>{255, 0, 0, 255, 255, 0, 0, 255, 0, 255, 0,
                                  255, 0, 255, 0, 255}));
  EXPECT_TRUE(source->At(2100000).cues.empty());
  EXPECT_EQ(source->At(1250000).cues, snapshot.cues);
}

TEST(SubtitleSampleTest, Tx3gUsesDeclaredTextLength) {
  using namespace std::string_view_literals;
  EXPECT_EQ(Tx3gText("\0\3"
                     "abcstyling"sv),
            "abc");
  EXPECT_TRUE(Tx3gText("\0\4"
                       "abc"sv)
                  .empty());
  EXPECT_TRUE(Tx3gText("\0\0"sv).empty());
}

TEST(SubtitleSampleTest, Tx3gDecodesUtf16InsideTheDeclaredTextLength) {
  using namespace std::string_view_literals;
  EXPECT_EQ(Tx3gText("\0\x08\xfe\xff\x4e\x2d\xd8\x3d\xde\x00"
                     "styl"sv),
            "\xe4\xb8\xad\xf0\x9f\x98\x80");
  EXPECT_EQ(Tx3gText("\0\x04\xff\xfe"
                     "A\0"sv),
            "A");
  EXPECT_TRUE(Tx3gText("\0\x04\xfe\xff\xd8\x3d"
                       "styl"sv)
                  .empty());
}

TEST(SubtitleSampleTest, BoxedWebVttExtractsEveryCueAndIgnoresEmptySamples) {
  const auto box = [](std::string_view type, std::string_view payload) {
    std::string result(4, '\0');
    result[3] = static_cast<char>(8 + payload.size());
    result.append(type);
    result.append(payload);
    return result;
  };
  const auto sample =
      box("vttc",
          box("iden", "a") + box("payl", "first") +
              box("sttg", "line:20%,center position:90%,line-left size:50%")) +
      box("vttc", box("payl", "second") + box("sttg", "line:-1 size:101%"));
  const auto cues = Mp4WebVttCues(sample);
  ASSERT_EQ(cues.size(), 2U);
  EXPECT_EQ(cues[0].payload, "first");
  ASSERT_TRUE(cues[0].layout);
  EXPECT_FLOAT_EQ(cues[0].layout->x, 0.9F);
  EXPECT_NEAR(cues[0].layout->width, 0.1F, 0.000001F);
  EXPECT_FLOAT_EQ(cues[0].layout->y, 0.2F);
  EXPECT_EQ(cues[0].layout->vertical, SubtitleLayout::Anchor::kMiddle);
  EXPECT_EQ(cues[1].payload, "second");
  EXPECT_FALSE(cues[1].layout);
  EXPECT_TRUE(Mp4WebVttCues(box("vtte", "")).empty());
  EXPECT_TRUE(
      Mp4WebVttCues(std::string_view(sample).substr(0, sample.size() - 1))
          .empty());
}
TEST(SubtitleTimelineTest, TtmlClipsIntervalsAndKeepsOverlappingRegions) {
  SubtitleTimeline timeline;
  ASSERT_TRUE(AddTtml(timeline, R"xml(
<tt xmlns="http://www.w3.org/ns/ttml" xmlns:tts="http://www.w3.org/ns/ttml#styling">
<head><layout>
<region xml:id="bottom" tts:origin="&#49;0% 80%" tts:extent="80% 15%" tts:displayAlign="after"/>
</layout></head>
<body><div begin="1s" region="bottom">
<p end="00:00:04.000">First &amp; <span><![CDATA[second]]></span><br/>New line</p>
<p begin="1s" dur="1s">Overlap</p>
</div></body></tt>)xml",
                      1500000, 4500000));
  EXPECT_TRUE(timeline.At(1499999).cues.empty());
  const auto first = timeline.At(1500000);
  ASSERT_EQ(first.cues.size(), 1U);
  EXPECT_EQ(std::get<std::string>(first.cues.front()->content),
            "First & second\nNew line");
  ASSERT_TRUE(first.cues.front()->layout);
  EXPECT_FLOAT_EQ(first.cues.front()->layout->y, 0.95F);
  EXPECT_EQ(first.cues.front()->layout->vertical, SubtitleLayout::Anchor::kEnd);
  EXPECT_EQ(timeline.At(2500000).cues.size(), 2U);
  EXPECT_EQ(timeline.At(3000000).cues.size(), 1U);
  EXPECT_TRUE(timeline.At(4500000).cues.empty());
}
TEST(SubtitleTimelineTest, TtmlUsesFrameMultiplierSubframesAndTicks) {
  SubtitleTimeline timeline;
  ASSERT_TRUE(AddTtml(timeline, R"xml(
<tt xmlns:timing="http://www.w3.org/ns/ttml#parameter"
    timing:frameRate="30" timing:frameRateMultiplier="1000 1001"
    timing:subFrameRate="2" timing:tickRate="1000">
<body><div>
<p begin="00:00:01:14.1" dur="500t">Frames</p>
<p begin="60f" end="3000t">Ticks</p>
</div></body></tt>)xml",
                      1500000, 2500000));
  EXPECT_TRUE(timeline.At(1499999).cues.empty());
  const auto first = timeline.At(1500000);
  ASSERT_EQ(first.cues.size(), 1U);
  EXPECT_EQ(std::get<std::string>(first.cues.front()->content), "Frames");
  EXPECT_TRUE(timeline.At(1983817).cues.empty());
  EXPECT_TRUE(timeline.At(2001999).cues.empty());
  const auto second = timeline.At(2002000);
  ASSERT_EQ(second.cues.size(), 1U);
  EXPECT_EQ(std::get<std::string>(second.cues.front()->content), "Ticks");
  EXPECT_TRUE(timeline.At(2500000).cues.empty());
}

TEST(SubtitleTimelineTest, TtmlDefaultsToOneTickPerSecondOrUsesSubframeRate) {
  SubtitleTimeline timeline;
  ASSERT_TRUE(AddTtml(timeline, R"xml(
<tt><body><p begin="1t" dur="30f">Default rates</p></body></tt>)xml"));
  EXPECT_TRUE(timeline.At(999999).cues.empty());
  EXPECT_EQ(timeline.At(1000000).cues.size(), 1U);
  EXPECT_TRUE(timeline.At(2000000).cues.empty());

  SubtitleTimeline subframes;
  ASSERT_TRUE(AddTtml(subframes, R"xml(
<tt xmlns:ttp="http://www.w3.org/ns/ttml#parameter"
    ttp:frameRate="25" ttp:subFrameRate="4">
<body><p begin="50t" dur="25t">Subframe ticks</p></body></tt>)xml"));
  EXPECT_TRUE(subframes.At(499999).cues.empty());
  EXPECT_EQ(subframes.At(500000).cues.size(), 1U);
  EXPECT_TRUE(subframes.At(750000).cues.empty());
}

TEST(SubtitleTimelineTest, TtmlRejectsInvalidFrameTiming) {
  SubtitleTimeline timeline;
  EXPECT_FALSE(AddTtml(timeline, R"xml(
<tt xmlns:ttp="http://www.w3.org/ns/ttml#parameter"
    ttp:frameRateMultiplier="1000 0">
<body><p dur="30f">Invalid rate</p></body></tt>)xml"));
  EXPECT_FALSE(AddTtml(timeline, R"xml(
<tt><body><div>
<p begin="00:00:00:30" dur="1s">Invalid frame</p>
<p begin="00:00:00:01.1" dur="1s">Invalid subframe</p>
<p begin="00:00:00.5:01" dur="1s">Mixed clocks</p>
</div></body></tt>)xml"));
  EXPECT_TRUE(timeline.At(0).cues.empty());
}

TEST(SubtitleTimelineTest, TtmlRejectsMalformedXmlAndDoctype) {
  SubtitleTimeline timeline;
  EXPECT_FALSE(AddTtml(timeline, "<tt><body><p>Unclosed</body></tt>"));
  EXPECT_FALSE(AddTtml(timeline,
                       "<!DOCTYPE tt SYSTEM 'file:///missing'>"
                       "<tt><body><p dur='1s'>External DTD</p></body></tt>"));
  EXPECT_FALSE(AddTtml(timeline,
                       "<!DOCTYPE tt [<!ENTITY text 'Internal DTD'>]>"
                       "<tt><body><p dur='1s'>&text;</p></body></tt>"));
  EXPECT_TRUE(timeline.At(0).cues.empty());
}
}  // namespace
}  // namespace ave::media
