// Montage — caption (subtitle) tracks: timed text on a sequence, generated
// from transcripts or imported, shown in the viewer, burned in or embedded
// on export, and written as SubRip, WebVTT or Scenarist SCC (CEA-608).
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace montage {

struct Project;
struct Sequence;
struct Clip;
struct Rational;
using FrameTime = int64_t;
using Id = uint64_t;

struct CaptionStyle {
    std::string font = "Sans Serif";
    double size = 0.05;            // text height, fraction of the frame height
    bool bold = false;
    double textR = 1, textG = 1, textB = 1;
    double boxOpacity = 0.75;      // background box, 0 = none
    double boxR = 0, boxG = 0, boxB = 0;
    double outline = 0;            // outline width, fraction of the text height
    double position = 0.92;        // bottom of the caption block, fraction of the frame height
    // Word animation, for captions on social video: 0 none, 1 word by word (each
    // appears as it is said), 2 highlight (the word being said in the highlight
    // colour), 3 pop (the same, a little larger), 4 one word (only the word being
    // said, large).
    int animation = 0;
    double hiR = 1, hiG = 0.84, hiB = 0.1;  // highlight colour
    double outlineR = 0, outlineG = 0, outlineB = 0;  // outline colour
    double shadow = 0;            // drop shadow offset, fraction of the text height; 0 = none
    double shadowOpacity = 0.6;
    bool allCaps = false;         // shown in capitals (the text itself is unchanged)
    bool operator==(const CaptionStyle&) const = default;
};

// Ready-made caption looks: from the
// classic boxed subtitle to bold social-video captions with the spoken word
// popping. A look sets the whole style.
struct CaptionLook {
    std::string id, name;
    CaptionStyle style;
};
const std::vector<CaptionLook>& captionLooks();
const CaptionLook* findCaptionLook(const std::string& id);

// Where a caption sits when not where the track's style puts every caption
// (bottom centre): at the top (clear of lower thirds and other text in the
// picture, as subtitle style guides ask) or in the middle, lined up left or
// right (to show who speaks).
enum CaptionVertical : int { kCaptionBottom = 0, kCaptionTop = 1, kCaptionMiddle = 2 };
enum CaptionAlign : int { kCaptionCentre = 0, kCaptionLeft = 1, kCaptionRight = 2 };

struct Caption {
    FrameTime start = 0;  // timeline frames; end is exclusive
    FrameTime end = 0;
    std::string text;     // lines separated by '\n'
    // When each word of the text is said, as fractions of the caption's length
    // (so moves and retimes keep them); empty, or not one per word, when unknown.
    std::vector<double> wordTimes;
    int vertical = kCaptionBottom;
    int align = kCaptionCentre;
    bool italic = false;  // the whole caption in italics (a voice off screen, a song, a thought), as subtitles mark them
    std::string colour;   // "#rrggbb": the text in this colour (a speaker's, as UK subtitles show who speaks); "" = the track's
    bool operator==(const Caption&) const = default;
};

// A caption's own colour ("#rrggbb") as red, green and blue (0-255); false when it has none (or it does not read).
bool captionColour(const Caption& c, int& r, int& g, int& b);
// The name of the colour closest to it of `names` (each with its red, green and blue), as formats with a few named
// colours write it (WebVTT's classes, teletext's).
struct NamedColour {
    const char* name;
    int r, g, b;
};
const char* nearestColour(int r, int g, int b, const std::vector<NamedColour>& names);

// A caption's place as a keypad digit, as ASS's \an tag and SubRip's {\an} write
// it (1-3 bottom, 4-6 middle, 7-9 top; left, centre, right), and back (anything
// but 1-9 is 2, bottom centre).
int captionKeypad(const Caption& c);
void setCaptionKeypad(Caption& c, int keypad);
// The keypad digit for an ASS/SSA alignment: `legacy` for SSA's numbering (1-3
// bottom, 5-7 top, 9-11 middle). 0 for none.
int keypadFromAss(int alignment, bool legacy);
// The place in words ("bottom", "top left", "middle right"), and a place from
// words like those ("top-left", "center", "right"); false for words it does not know.
std::string captionPlaceName(const Caption& c);
std::vector<std::string> captionPlaceNames();  // every one of them
bool parseCaptionPlace(const std::string& words, int& vertical, int& align);

struct CaptionTrack {
    Id id = 0;
    std::string name = "Subtitles";
    std::string language = "en";  // ISO 639-1
    bool visible = true;          // shown in the viewer, burned in when exporting with burn-in
    CaptionStyle style;
    std::vector<Caption> captions;  // sorted by start, never overlapping
    // The caption format the track was made for, as an FCPXML caption role names it ("SRT", "ITT" or "CEA608"); ""
    // none in particular.
    std::string format;
    bool operator==(const CaptionTrack&) const = default;
};

// The track the viewer shows and exports burn in or embed: the given one, or
// the first visible track when id is 0. nullptr if there is none.
const CaptionTrack* captionTrackFor(const Sequence& seq, Id id = 0);

// The caption on screen at frame t, or nullptr.
const Caption* captionAt(const CaptionTrack& track, FrameTime t);
// Index of the caption at or after t (captions.size() if none).
size_t captionIndexAt(const CaptionTrack& track, FrameTime t);

// When each word of the caption is said (fractions of its length): its word
// times, or else spread over it by the words' lengths.
std::vector<double> captionWordStarts(const Caption& c);
// The word being said at frame t (-1 before the caption, the last word after it).
int captionWordAt(const Caption& c, FrameTime t);

// Sorts, drops empty or zero-length captions and trims overlaps.
void normalizeCaptions(std::vector<Caption>& captions);

// Breaks text into at most `maxLines` lines of about `lineChars` characters,
// balancing the line lengths.
std::string wrapCaptionText(const std::string& text, int lineChars = 42, int maxLines = 2);

// A translated copy of a track: the same timings and style, each caption's
// text replaced (in order) and re-wrapped, word timings dropped (the words
// are new). Named "<name> (<languageName>)".
CaptionTrack translatedTrack(const CaptionTrack& source, const std::vector<std::string>& texts, Id id, const std::string& language,
                             const std::string& languageName);
// Each caption's text as one line, for translating.
std::vector<std::string> captionTexts(const CaptionTrack& track);

struct CaptionRules {
    int lineChars = 42;        // characters per line
    int maxLines = 2;
    double maxSeconds = 7.0;   // longest caption
    double minSeconds = 0.8;   // shortest caption (extended into the following gap)
};

// Captions for the sequence from the transcripts of the media its clips use:
// each word is placed where its clip plays it (following trims, speed and
// track mutes) and the words are grouped into readable captions, a new one
// where the speaker changes. With `speakers`, who says each caption ("" when
// the transcript does not know).
std::vector<Caption> captionsFromTranscripts(const Project& p, const Sequence& seq, const CaptionRules& rules = {},
                                             std::vector<std::string>* speakers = nullptr);

// What the sequence says (its transcripts, as captionsFromTranscripts reads them) one sentence to a caption
// (sentenceSpans: to a word ending one, or a pause), from its first word's start to its last word's end, with each
// word's time; named "Transcript", in the language most of its transcribed clips are in. Translated (translatedTrack),
// every sentence keeps its time: the transcript in another language, timed to the original words.
CaptionTrack transcriptSentenceTrack(const Project& p, const Sequence& seq);

// SubRip / WebVTT text for the captions (times from the sequence frame rate).
std::string captionsToSrt(const std::vector<Caption>& captions, Rational fps);
std::string captionsToVtt(const std::vector<Caption>& captions, Rational fps);

// Reads any of the formats below, told apart by their content: SubRip,
// WebVTT, Scenarist SCC, MacCaption MCC, TTML / IMSC / DFXP, EBU STL and ASS / SSA. Markup is removed; a caption in
// italics throughout (SubRip's and WebVTT's <i>, TTML's fontStyle, ASS's \i1) is marked italic.
bool parseSubtitles(const std::string& text, Rational fps, std::vector<Caption>& out, std::string* error = nullptr);

// Scenarist SCC: CEA-608 pop-on captions on channel 1 at 29.97 fps drop frame,
// bottom rows, up to 32 characters per row.
std::string captionsToScc(const std::vector<Caption>& captions, Rational fps);
// CEA-608 (line 21) captions as they are sent: byte pairs (with parity) for caption channel 1, one per frame at
// 29.97 a second, by frame of that rate (pop-on: loaded ahead, shown at a caption's start, cleared at its end); a
// new burst of pairs starts a line of an SCC file. SCC files and embedded A/53 captions carry these.
struct Cc608Pair {
    int64_t frame = 0;
    uint16_t pair = 0;
    bool lineStart = false;
};
std::vector<Cc608Pair> captionsTo608(const std::vector<Caption>& captions, Rational fps);
// Captions from caption channel 1 of CEA-608 byte pairs and when each came (seconds, in order), as a decoder shows
// them (pop-on, paint-on and roll-up). False if no caption is found.
// Captions timed in a clip's media (frames at the sequence's rate) placed where the clip plays them on the timeline,
// cut to the clip (trims, speed and reverse followed).
std::vector<Caption> captionsThroughClip(const Clip& c, const std::vector<Caption>& source);
// `channel`: the data channel of the pairs' field to read (1, or 2 when its control codes have bit 3 set: CC2 on field 1,
// CC4 on field 2). With `building`, roll-up and paint-on captions are made as a viewer sees them build: a caption ends
// as each line begins on screen and the next holds the lines up then and the new one (roll-up's whole window, not a
// line alone).
bool captionsFrom608(const std::vector<std::pair<double, uint16_t>>& pairs, Rational fps, std::vector<Caption>& out,
                     std::string* error = nullptr, int channel = 1, bool building = false);
// Reads SCC: CEA-608 channel 1 pop-on, paint-on and roll-up captions (each
// roll-up line becomes a caption, up until the next one).
bool parseScc(const std::string& text, Rational fps, std::vector<Caption>& out, std::string* error = nullptr);

// TTML in the IMSC 1.1 Text profile (Netflix, broadcasters; DFXP is the same
// family): times as media clock time, lines as <br/>, the style's colours.
std::string captionsToTtml(const std::vector<Caption>& captions, Rational fps, const std::string& language = "en",
                           const CaptionStyle& style = {});
// TTML in IMSC 1.3's Text Profile (W3C, 2026): the IMSC 1.1 document above signalled by ttp:contentProfiles (IMSC 1.3's
// designator, and IMSC 1.1's, which it conforms to as well), with the picture's aspect ratio (ttp:displayAspectRatio)
// when `width` and `height` are given. Read back by parseTtml.
std::string captionsToImsc13(const std::vector<Caption>& captions, Rational fps, const std::string& language = "en",
                             const CaptionStyle& style = {}, int width = 0, int height = 0);
// EBU-TT-D's optional document metadata (its ebuttm:documentMetadata, from EBU Tech 3390): each left out when "" or -1.
struct EbuTtDMetadata {
    std::string originatingSystem;  // the software and version that made the document
    std::string aspectRatio;        // of the picture it was made for, width:height ("16:9")
    std::string activeFormat;       // the picture's Active Format Description code, as SMPTE ST 2016-1 numbers it
    // Where the picture is when its AFD alone does not say (bar data, progressive lines and pixels from 0): the last
    // line of the bar at the top and the first of the bar at the bottom, or else the last pixel of the bar at the left
    // and the first of the bar at the right (one pair or the other, never both).
    int topBarEnd = -1, bottomBarStart = -1, leftBarEnd = -1, rightBarStart = -1;
    bool operator==(const EbuTtDMetadata&) const = default;
};
// What Montage writes by default: itself and its version as the originating system, the sequence's aspect ratio.
EbuTtDMetadata ebuTtDMetadataFor(const Sequence& seq);
// The optional metadata an EBU-TT-D document carries (false when it has none).
bool readEbuTtDMetadata(const std::string& document, EbuTtDMetadata& out);
// EBU-TT-D (EBU Tech 3380 v1.0.1), the TTML profile European broadcasters deliver subtitles in: media times in
// hh:mm:ss.sss, regions in percent of the picture, every style by reference (a caption's own colour too), its
// conformance and `metadata` in the document's metadata. Read back by parseTtml.
std::string captionsToEbuTtD(const std::vector<Caption>& captions, Rational fps, const std::string& language = "en",
                             const CaptionStyle& style = {}, const EbuTtDMetadata& metadata = {});
// Reads TTML: clock times (with frames at ttp:frameRate) and offsets (h, m, s,
// ms, f, t), times nested in body and div, spans and <br/>.
bool parseTtml(const std::string& text, Rational fps, std::vector<Caption>& out, std::string* error = nullptr);

// EBU Tech 3264 STL, the European broadcast subtitle file: binary, a GSI block
// and a 128-byte TTI block per subtitle, at 25 fps (STL25.01) or 30
// (STL30.01, for every other rate), Latin text (ISO 6937) as centred
// double-height teletext lines at the bottom.
std::string captionsToStl(const std::vector<Caption>& captions, Rational fps, const std::string& language = "en",
                          const std::string& title = {});
// Reads STL (times from its start-of-programme timecode on, comments skipped).
bool parseStl(const std::string& data, Rational fps, std::vector<Caption>& out, std::string* error = nullptr);

// Advanced SubStation Alpha: the track's style (font, size, colours, box or
// outline, height) at the frame size, so players draw it as the viewer does.
std::string captionsToAss(const std::vector<Caption>& captions, Rational fps, const CaptionStyle& style, int width, int height);
bool parseAss(const std::string& text, Rational fps, std::vector<Caption>& out, std::string* error = nullptr);

// Digital cinema subtitles (SMPTE ST 428-7:2014, the SubtitleReel a DCP's timed text track file carries): one Font
// with the track's size (points of a screen 11 inches high), colour and outline or shadow (a box becomes a border, as
// cinema servers draw no boxes), a Subtitle per caption with a Text per line placed from the bottom, top or middle,
// left, centre or right, and italic captions in an italic Font. Times count `editRate` frames a second from the reel's
// start (the captions' own times, already in those frames).
struct DcstInfo {
    std::string id;                 // the document's UUID (the track file's resource id)
    std::string title;              // ContentTitleText
    std::string annotation;
    std::string issueDate;          // xs:dateTime
    std::string language = "en";    // RFC 5646
    int editRate = 24;
    int reel = 1;
    std::string fontUuid;           // the LoadFont resource's UUID (the font in the track file)
    std::string fontId = "Font1";
};
std::string captionsToDcst(const std::vector<Caption>& captions, const CaptionStyle& style, const DcstInfo& info);
// The same captions as an Interop DCP's subtitles (DCSubtitle, version 1.0): SubtitleID (info.id, as the composition
// names the asset), MovieTitle, ReelNumber and Language, the font loaded from `fontFile` beside the XML, times in ticks
// of 4 ms from the reel's start (each frame's start to the nearest tick).
std::string captionsToInteropSubtitle(const std::vector<Caption>& captions, const CaptionStyle& style, const DcstInfo& info,
                                      const std::string& fontFile);
// Reads ST 428-7 (2007, 2010 and 2014) and Interop DCSubtitle XML: times (edit units, or Interop's 4 ms ticks) from
// StartTime on, lines, place, italics; `info` (when given) gets the id, language, edit rate and font id.
bool parseDcst(const std::string& xml, Rational fps, std::vector<Caption>& out, std::string* error = nullptr, DcstInfo* info = nullptr);

// A caption track in the format a file extension names: srt, vtt, scc, mcc (core/Cea708.h), ttml
// (also xml, dfxp), stl, ass (also ssa), or ebu-tt-d and imsc-1.3 (format names: their files end in .xml and .ttml).
// Empty for an unknown extension. EBU-TT-D carries `ebu`'s metadata, else ebuTtDMetadataFor the sequence.
bool captionFormatKnown(const std::string& extension);
std::string exportCaptions(const CaptionTrack& track, const Sequence& seq, const std::string& extension, const EbuTtDMetadata* ebu = nullptr);

}  // namespace montage
