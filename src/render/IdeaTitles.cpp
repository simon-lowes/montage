#include "IdeaTitles.h"

#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>

#include "core/Transcript.h"
#include "media/LanguageModel.h"

namespace montage {

namespace {

// splitmix64: the same numbers from the same seed on every platform.
struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed ^ 0x5bd1e9955bd1e995ull) {}
    uint64_t next() {
        uint64_t z = (s += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }
    size_t below(size_t n) { return n ? size_t(next() % n) : 0; }
};

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string sentenceCase(std::string s) {
    if (!s.empty()) s[0] = char(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

std::string trimmed(const std::string& s) { return QString::fromStdString(s).simplified().toStdString(); }

// Words a title or a theme must never use: names that belong to other products, and the module name that is not a
// label (see the design's names).
bool forbidden(const std::string& text) {
    static const char* const kWords[] = {"magnetic", "storyline", "magic movie", "autocut", "auto cut", "beat sync",
                                         "beat detection", "remix", "smart moments", "shorts"};
    const std::string l = lower(text);
    for (const char* w : kWords)
        if (l.find(w) != std::string::npos) return true;
    return false;
}

// Words that say nothing about what the footage shows.
const std::set<std::string>& stopWords() {
    static const std::set<std::string> words = {
        "a", "an", "the", "and", "or", "but", "of", "in", "on", "at", "to", "for", "from", "with", "without", "by",
        "is", "are", "was", "were", "be", "been", "being", "it", "its", "this", "that", "these", "those", "there",
        "here", "they", "them", "their", "he", "she", "his", "her", "him", "we", "you", "your", "our", "i", "me", "my",
        "as", "into", "onto", "over", "under", "up", "down", "out", "off", "about", "near", "next", "behind", "front",
        "while", "who", "which", "what", "where", "when", "how", "very", "some", "one", "two", "three", "other",
        "another", "each", "all", "both", "has", "have", "had", "can", "will", "just", "not", "no", "so", "then",
        "than", "also", "too", "more", "most", "much", "many", "like", "well", "yeah", "okay", "oh", "um", "uh",
        "image", "picture", "photo", "photograph", "video", "frame", "shot", "scene", "view", "camera", "shows",
        "showing", "shown", "background", "foreground", "side", "left", "right", "top", "bottom", "middle", "center",
        "centre", "close", "closeup", "standing", "sitting", "wearing", "holding", "looking", "appears", "seems",
        "large", "small", "big", "little", "group", "several", "lot", "lots", "thing", "things", "something",
        "really", "know", "think", "going", "get", "got", "say", "said", "see", "look", "make", "made", "want",
        "image's", "it's", "that's", "there's", "don't", "i'm", "we're", "you're", "they're", "let's"};
    return words;
}

bool contentWord(const std::string& w) { return w.size() >= 3 && !stopWords().count(w) && std::isalpha(static_cast<unsigned char>(w[0])); }

std::vector<std::string> wordsOf(const std::string& line) {
    std::vector<std::string> out;
    static const QRegularExpression word(QStringLiteral("[A-Za-z][A-Za-z']*"));
    auto it = word.globalMatch(QString::fromStdString(line));
    while (it.hasNext()) out.push_back(lower(it.next().captured(0).toStdString()));
    return out;
}

// Content words in the footage, commonest first (ties in the order first met).
std::vector<std::pair<std::string, int>> commonWords(const std::vector<std::string>& lines) {
    std::map<std::string, int> count, first;
    int order = 0;
    for (const std::string& line : lines)
        for (const std::string& w : wordsOf(line))
            if (contentWord(w)) {
                if (!count.count(w)) first[w] = order++;
                ++count[w];
            }
    std::vector<std::pair<std::string, int>> out(count.begin(), count.end());
    std::sort(out.begin(), out.end(), [&](const auto& a, const auto& b) {
        return a.second != b.second ? a.second > b.second : first[a.first] < first[b.first];
    });
    return out;
}

std::string paceWord(const std::string& pace) { return lower(trimmed(pace)); }

std::string shapeWord(const std::string& shape) {
    const std::string s = lower(shape);
    if (s == "phone") return "vertical";
    if (s == "square") return "square";
    return {};
}

std::string compose(const std::string& name, const IdeaTitleRequest& r) {
    std::string text = name;
    if (r.seconds > 0) text += ", " + lengthWords(r.seconds);
    if (const std::string p = paceWord(r.pace); !p.empty()) text += ", " + p;
    if (const std::string s = shapeWord(r.shape); !s.empty() && lower(name).find(s) == std::string::npos) text += ", " + s;
    return text;
}

std::vector<std::string> recipeNames(const IdeaTitleRequest& r) {
    const std::string id = lower(r.recipe);
    if (id == "best-moments") return {"Best moments", "The best bits", "The liveliest bits", "Best of the day"};
    if (id == "music-cut") return {"Cut to the music", "On the beat", "In time with the music", "Set to music"};
    if (id == "story") return {"The story", "In their own words", "What was said", "The story so far"};
    if (id == "theme") return {"A theme", "One subject", "All of a kind"};
    if (id == "vertical") return {"Vertical short", "For phones", "A quick vertical cut"};
    if (id.rfind("polish", 0) == 0) return {"A tidier cut", "Polished up", "A cleaner cut"};
    if (!trimmed(r.name).empty()) return {sentenceCase(trimmed(r.name))};
    return {"A new idea"};
}

constexpr int kMostNameLength = 40;

// At most kMostNameLength characters (whole characters, not bytes).
std::string shortened(const std::string& name) {
    return QString::fromStdString(name).left(kMostNameLength).trimmed().toStdString();
}

}  // namespace

std::string lengthWords(double seconds) {
    const long total = std::max(1L, std::lround(seconds));
    const long minutes = total / 60, secs = total % 60;
    auto unit = [](long n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); };
    if (minutes == 0) return unit(secs, "second", "seconds");
    std::string out = unit(minutes, "minute", "minutes");
    if (secs) out += " " + unit(secs, "second", "seconds");
    return out;
}

IdeaTitle templateIdeaTitle(const IdeaTitleRequest& r) {
    Rng rng(r.seed);
    std::vector<std::string> names;
    std::string subject = r.subject;
    std::replace(subject.begin(), subject.end(), ',', ' ');
    subject = trimmed(subject);
    if (!subject.empty() && !forbidden(subject)) {
        const std::string s = lower(subject);
        names = {sentenceCase(s), "All about " + s, "Just " + s};
    } else {
        names = recipeNames(r);
        // The footage's commonest subject makes a name of its own ("Beach day").
        const auto common = commonWords(r.footage);
        if (!common.empty() && !forbidden(common[0].first)) {
            const std::string k = common[0].first;
            names.push_back(sentenceCase(k) + " day");
            names.push_back(sentenceCase(k) + " moments");
        }
    }
    std::string name = names[rng.below(names.size())];
    name = shortened(name);
    return {compose(name, r), name, false};
}

IdeaTitle ideaTitle(const IdeaTitleRequest& r, const LanguageModel* model, const std::atomic<bool>* cancel) {
    const IdeaTitle fallback = templateIdeaTitle(r);
    if (!model) return fallback;
    WriteRequest w;
    w.system = "You name short home videos. Answer with a name of one to four plain words, nothing else.";
    std::string about = "A short video";
    const std::string id = lower(r.recipe);
    if (id == "best-moments") about += " of the liveliest moments";
    else if (id == "music-cut") about += " cut to music";
    else if (id == "story") about += " telling the story from what is said";
    else if (id == "vertical") about += " for phones";
    else if (id.rfind("polish", 0) == 0) about += ", tidied up";
    if (!trimmed(r.subject).empty()) about += " about " + trimmed(r.subject);
    w.prompt = about + ".";
    if (!r.footage.empty()) {
        w.prompt += "\nWhat the footage shows and says:";
        for (size_t i = 0; i < r.footage.size() && i < 12; ++i) w.prompt += "\n- " + r.footage[i];
    }
    w.prompt += "\nName:";
    w.grammar = "root ::= word (\" \" word){0,3}\nword ::= [A-Za-z] [a-z']{0,13}";
    w.maxTokens = 24;
    w.variety = 0.8;
    w.seed = r.seed;
    std::string err;
    std::string name = trimmed(model->write(w, &err, {}, cancel));
    if (name.empty() || forbidden(name)) return fallback;
    name = sentenceCase(name);
    name = shortened(name);
    IdeaTitle t{compose(name, r), name, true};
    return parseIdeaTitle(t.text) ? t : fallback;
}

bool parseIdeaTitle(const std::string& text, IdeaTitleParts* out) {
    static const QRegularExpression form(QStringLiteral(
        "^([A-Z0-9][^,\\n]{0,39}?)(?:, (\\d+ (?:seconds?|minutes?)(?: \\d+ seconds?)?))?(?:, (calm|steady|lively))?(?:, (?:vertical|square))?$"));
    const auto m = form.match(QString::fromStdString(text));
    if (!m.hasMatch() || m.captured(1).trimmed().isEmpty()) return false;
    if (out) *out = {m.captured(1).toStdString(), m.captured(2).toStdString(), m.captured(3).toStdString()};
    return true;
}

std::vector<std::string> footageLines(const Project& p, const std::vector<Id>& media, size_t most) {
    std::vector<const MediaItem*> items;
    if (media.empty())
        for (const MediaItem& m : p.media) items.push_back(&m);
    else
        for (Id id : media)
            if (const MediaItem* m = p.findMedia(id)) items.push_back(m);
    std::vector<std::string> lines;
    std::set<std::string> seen;
    auto add = [&](const std::string& raw) {
        std::string line = trimmed(raw);
        line = QString::fromStdString(line).left(160).trimmed().toStdString();
        if (line.empty() || lines.size() >= most || !seen.insert(lower(line)).second) return;
        lines.push_back(line);
    };
    for (const MediaItem* m : items)
        for (const ShotDescription& d : m->shots) add(d.text);
    for (const MediaItem* m : items)
        if (m->transcript)
            for (const TranscriptSegment& s : m->transcript->segments) add(s.text);
    return lines;
}

std::vector<std::string> suggestThemes(const Project& p, const std::vector<Id>& media, uint64_t seed, int count,
                                       const LanguageModel* model, const std::atomic<bool>* cancel) {
    if (count <= 0) return {};
    const std::vector<std::string> lines = footageLines(p, media, 40);
    const auto common = commonWords(lines);
    if (common.empty()) return {};
    std::set<std::string> known;
    for (const auto& [w, n] : common) known.insert(w);
    std::vector<std::string> out;
    auto take = [&](const std::string& raw) {
        const std::string theme = lower(trimmed(raw));
        if (theme.empty() || forbidden(theme) || int(out.size()) >= count) return;
        if (std::find(out.begin(), out.end(), theme) != out.end()) return;
        // Every word of a theme is one the footage itself uses (a theme picks shots by its words alone), and at
        // least one of them says what is shown.
        bool any = false;
        for (const std::string& w : wordsOf(theme)) {
            if (contentWord(w) && !known.count(w)) return;
            any = any || known.count(w);
        }
        if (any) out.push_back(theme);
    };
    if (model) {
        WriteRequest w;
        w.system = "You find the subjects of home videos. Answer with short subjects of one to three words, one per line.";
        w.prompt = "What the footage shows and says:";
        for (size_t i = 0; i < lines.size() && i < 24; ++i) w.prompt += "\n- " + lines[i];
        w.prompt += "\nSubjects:\n";
        w.grammar = "root ::= item{1," + std::to_string(std::min(count, 8)) + "}\nitem ::= word (\" \" word){0,2} \"\\n\"\nword ::= [a-z]{2,14}";
        w.maxTokens = 16 * std::min(count, 8);
        w.variety = 0.8;
        w.seed = seed;
        std::string err;
        const QStringList answer = QString::fromStdString(model->write(w, &err, {}, cancel)).split('\n', Qt::SkipEmptyParts);
        for (const QString& line : answer) take(line.toStdString());
    }
    // The commonest subjects, the seed choosing among those nearly as common (at least half as often met as the
    // commonest left).
    std::vector<std::pair<std::string, int>> left = common;
    Rng rng(seed);
    while (int(out.size()) < count && !left.empty()) {
        size_t band = 1;
        while (band < left.size() && left[band].second * 2 >= left[0].second) ++band;
        const size_t pick = rng.below(band);
        take(left[pick].first);
        left.erase(left.begin() + long(pick));
    }
    return out;
}

std::shared_ptr<LanguageModel> installedLanguageModel() {
    if (!languageModelAvailable() || !languageModel().installed()) return nullptr;
    return LanguageModel::load();
}

}  // namespace montage
