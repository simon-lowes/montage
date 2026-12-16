#include "WordAlign.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "Beats.h"
#include "Transcriber.h"
#include "core/TextStats.h"

namespace montage {

namespace {

// How many letters a word counts for when time is shared out by its letters (a space's worth on top).
double letterWeight(const std::string& word) { return double(std::max<size_t>(1, wordKey(word).size())) + 1; }

// The time `share` (0-1) of the way through the sounded stretches, the quiet between them skipped.
double alongSound(const std::vector<std::pair<double, double>>& sounded, double share) {
    double total = 0;
    for (const auto& [a, b] : sounded) total += b - a;
    double left = std::clamp(share, 0.0, 1.0) * total;
    for (const auto& [a, b] : sounded) {
        if (left <= b - a) return a + left;
        left -= b - a;
    }
    return sounded.back().second;
}

// The recognised words (whisper) matched to the typed ones in order, by their keys (longest common run): for each
// typed word, the recognised word it is, or -1.
std::vector<int> matchWords(const std::vector<std::string>& typed, const std::vector<TranscriptWord>& heard) {
    const size_t n = typed.size(), m = heard.size();
    std::vector<std::vector<int>> lcs(n + 1, std::vector<int>(m + 1, 0));
    for (size_t i = n; i-- > 0;)
        for (size_t j = m; j-- > 0;)
            lcs[i][j] = wordKey(typed[i]) == wordKey(heard[j].text) && !wordKey(typed[i]).empty() ? lcs[i + 1][j + 1] + 1
                                                                                                   : std::max(lcs[i + 1][j], lcs[i][j + 1]);
    std::vector<int> out(n, -1);
    for (size_t i = 0, j = 0; i < n && j < m;) {
        if (wordKey(typed[i]) == wordKey(heard[j].text) && !wordKey(typed[i]).empty())
            out[i++] = int(j++);
        else if (lcs[i + 1][j] >= lcs[i][j + 1])
            ++i;
        else
            ++j;
    }
    return out;
}

}  // namespace

std::vector<std::pair<double, double>> soundedStretches(const std::vector<float>& mono, int rate, double minPause, double floorDb) {
    std::vector<std::pair<double, double>> out;
    if (rate <= 0 || mono.empty()) return out;
    const size_t hop = std::max<size_t>(1, size_t(rate) / 200);  // 5 ms
    const size_t frames = (mono.size() + hop - 1) / hop;
    std::vector<double> db(frames);
    for (size_t f = 0; f < frames; ++f) {
        double sum = 0;
        const size_t a = f * hop, b = std::min(mono.size(), a + hop);
        for (size_t i = a; i < b; ++i) sum += double(mono[i]) * mono[i];
        db[f] = 10 * std::log10(sum / double(b - a) + 1e-20);
    }
    const double peak = *std::max_element(db.begin(), db.end());
    if (peak < -80) return out;  // silence
    std::vector<double> sorted = db;
    std::nth_element(sorted.begin(), sorted.begin() + long(frames / 10), sorted.end());
    const double floor = sorted[frames / 10];
    // At most `floorDb` below the loudest, and well clear of the noise when there is some.
    const double threshold = std::min(peak - 15, std::max(peak - floorDb, floor + 10));
    const float amplitude = float(std::pow(10.0, threshold / 20));
    // Frames above it, then each run's edges found to the sample.
    for (size_t f = 0; f < frames;) {
        if (db[f] < threshold) {
            ++f;
            continue;
        }
        size_t g = f;
        while (g < frames && db[g] >= threshold) ++g;
        size_t first = f * hop, last = std::min(mono.size(), g * hop) - 1;
        const size_t lookBack = f > 0 ? (f - 1) * hop : 0;
        for (size_t i = lookBack; i < first; ++i)
            if (std::fabs(mono[i]) >= amplitude) {
                first = i;
                break;
            }
        while (first < last && std::fabs(mono[first]) < amplitude) ++first;
        const size_t lookOn = std::min(mono.size(), (g + 1) * hop);
        for (size_t i = lookOn; i-- > last + 1;)
            if (std::fabs(mono[i]) >= amplitude) {
                last = i;
                break;
            }
        while (last > first && std::fabs(mono[last]) < amplitude) --last;
        const double a = double(first) / rate, b = double(last + 1) / rate;
        if (!out.empty() && a - out.back().second < minPause)
            out.back().second = b;
        else
            out.push_back({a, b});
        f = g;
    }
    return out;
}

bool alignWords(const std::vector<float>& mono, int rate, const std::vector<std::string>& words, std::vector<TranscriptWord>& out,
                const WordAlignOptions& options, const std::atomic<bool>* cancel, std::string* error) {
    out.clear();
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        return false;
    };
    if (words.empty()) return true;
    const auto sounded = soundedStretches(mono, rate, options.minPause);
    if (sounded.empty()) return fail("Nothing is heard in the speech");
    const size_t n = words.size();

    // Where each word roughly is: shared out by letters over the sounded time, or where speech-to-text heard it.
    std::vector<double> start(n), end(n);
    std::vector<double> cumulative(n + 1, 0);
    for (size_t i = 0; i < n; ++i) cumulative[i + 1] = cumulative[i] + letterWeight(words[i]);
    for (size_t i = 0; i < n; ++i) {
        start[i] = alongSound(sounded, cumulative[i] / cumulative[n]);
        end[i] = alongSound(sounded, cumulative[i + 1] / cumulative[n]);
    }
    if (!options.model.empty() && transcriberAvailable()) {
        std::vector<float> at16k;
        if (rate == 16000)
            at16k = mono;
        else
            for (double t = 0; t * rate < double(mono.size() - 1); t += 1.0 / 16000) {
                const double x = t * rate;
                const size_t i = size_t(x);
                at16k.push_back(float(mono[i] + (mono[std::min(i + 1, mono.size() - 1)] - mono[i]) * (x - double(i))));
            }
        TranscribeOptions to;
        to.model = options.model;
        to.language = options.language;
        to.vocabulary = words;
        Transcript heard;
        std::string err;
        if (transcribeSamples(at16k, to, heard, {}, cancel, &err)) {
            std::vector<TranscriptWord> said;
            for (const TranscriptSegment& s : heard.segments) said.insert(said.end(), s.words.begin(), s.words.end());
            const std::vector<int> match = matchWords(words, said);
            // Speech-to-text's times are taken only when they read as the sound does: most words matched, in order,
            // each heard where something is sounded (its times can fall all together on a short clip).
            size_t matched = 0, sounding = 0;
            double last = -1;
            bool ordered = true;
            for (size_t i = 0; i < n; ++i) {
                if (match[i] < 0) continue;
                const TranscriptWord& w = said[size_t(match[i])];
                ++matched;
                ordered = ordered && w.start >= last && w.end > w.start;
                last = w.start;
                const double mid = (w.start + w.end) / 2;
                for (const auto& s : sounded)
                    if (mid >= s.first - 0.05 && mid <= s.second + 0.05) {
                        ++sounding;
                        break;
                    }
            }
            const bool believable = ordered && matched * 2 >= n && sounding * 4 >= matched * 3;
            // Matched words take the times heard; the words between two matches share the time between them by letters.
            std::vector<size_t> anchors;
            for (size_t i = 0; i < n; ++i)
                if (believable && match[i] >= 0) {
                    start[i] = said[size_t(match[i])].start;
                    end[i] = std::max(start[i], said[size_t(match[i])].end);
                    anchors.push_back(i);
                }
            for (size_t k = 0; k + 1 < anchors.size(); ++k) {
                const size_t a = anchors[k], b = anchors[k + 1];
                if (b == a + 1) continue;
                const double from = end[a], to = std::max(from, start[b]);
                for (size_t i = a + 1; i < b; ++i) {
                    start[i] = from + (to - from) * (cumulative[i] - cumulative[a + 1]) / (cumulative[b] - cumulative[a + 1]);
                    end[i] = from + (to - from) * (cumulative[i + 1] - cumulative[a + 1]) / (cumulative[b] - cumulative[a + 1]);
                }
            }
        } else if (cancel && cancel->load()) {
            return fail("Cancelled");
        }
    }

    // Each boundary between two words goes into a pause heard there, or stays where it was put: the pauses and the
    // boundaries matched in order (dynamic programming), a boundary far from any pause left alone, a pause left
    // without a boundary costing more the longer it is (a long pause inside a word is unlikely).
    std::vector<std::pair<double, double>> pauses;
    for (size_t i = 0; i + 1 < sounded.size(); ++i) pauses.push_back({sounded[i].second, sounded[i + 1].first});
    const size_t nb = n - 1, ng = pauses.size();
    const double inf = std::numeric_limits<double>::infinity(), alone = 0.35;
    std::vector<std::vector<double>> cost(nb + 1, std::vector<double>(ng + 1, inf));
    std::vector<std::vector<int>> how(nb + 1, std::vector<int>(ng + 1, -1));  // 0 matched, 1 boundary alone, 2 pause unused
    cost[0][0] = 0;
    auto boundary = [&](size_t k) { return (end[k] + start[k + 1]) / 2; };
    for (size_t k = 0; k <= nb; ++k)
        for (size_t j = 0; j <= ng; ++j) {
            const double c = cost[k][j];
            if (c == inf) continue;
            if (k < nb && j < ng) {
                const double b = boundary(k), mid = (pauses[j].first + pauses[j].second) / 2;
                const double off = b < pauses[j].first ? pauses[j].first - b : b > pauses[j].second ? b - pauses[j].second : 0;
                if (const double v = c + off + 0.1 * std::fabs(b - mid); v < cost[k + 1][j + 1]) cost[k + 1][j + 1] = v, how[k + 1][j + 1] = 0;
            }
            if (k < nb && c + alone < cost[k + 1][j]) cost[k + 1][j] = c + alone, how[k + 1][j] = 1;
            if (j < ng) {
                const double unused = 0.15 + 2 * (pauses[j].second - pauses[j].first);
                if (c + unused < cost[k][j + 1]) cost[k][j + 1] = c + unused, how[k][j + 1] = 2;
            }
        }
    std::vector<int> pauseOf(nb, -1);
    for (size_t k = nb, j = ng; k > 0 || j > 0;) {
        const int h = how[k][j];
        if (h == 0) pauseOf[--k] = int(--j);
        else if (h == 1) --k;
        else --j;
    }
    out.resize(n);
    for (size_t i = 0; i < n; ++i) out[i].text = words[i];
    out.front().start = sounded.front().first;
    out.back().end = sounded.back().second;
    for (size_t k = 0; k < nb; ++k) {
        if (pauseOf[k] >= 0) {
            out[k].end = pauses[size_t(pauseOf[k])].first;
            out[k + 1].start = pauses[size_t(pauseOf[k])].second;
        } else {
            // Said without a pause: at the quietest 5 ms within 40 ms of where it was put.
            const double b = boundary(k);
            const size_t hop = std::max<size_t>(1, size_t(rate) / 200);
            double best = b, quietest = inf;
            for (double t = b - 0.04; t <= b + 0.04; t += 0.005) {
                const size_t a = size_t(std::max(0.0, t * rate));
                if (a + hop > mono.size()) break;
                double sum = 0;
                for (size_t i = a; i < a + hop; ++i) sum += double(mono[i]) * mono[i];
                if (sum < quietest) quietest = sum, best = t + 0.0025;
            }
            out[k].end = out[k + 1].start = best;
        }
    }
    // In order, each with some length.
    for (size_t i = 0; i < n; ++i) {
        if (i > 0) out[i].start = std::max(out[i].start, out[i - 1].end);
        out[i].end = std::max(out[i].end, out[i].start + 0.01);
    }
    return true;
}

bool alignTextToFile(const std::string& path, const std::string& text, const std::string& language, Transcript& out,
                     const WordAlignOptions& options, const std::atomic<bool>* cancel, std::string* error) {
    std::vector<float> mono;
    if (!decodeMono(path, 16000, mono, cancel, error)) return false;
    std::vector<std::string> words;
    std::string word;
    for (char c : text + ' ') {
        if (c == ' ' || c == '\n' || c == '\t') {
            if (!word.empty()) words.push_back(word);
            word.clear();
        } else {
            word += c;
        }
    }
    WordAlignOptions o = options;
    if (o.language == "auto" && !language.empty()) o.language = language;
    TranscriptSegment seg;
    if (!alignWords(mono, 16000, words, seg.words, o, cancel, error)) return false;
    out = Transcript();
    out.language = language;
    out.model = "aligned";
    seg.text = text;
    if (!seg.words.empty()) seg.start = seg.words.front().start, seg.end = seg.words.back().end;
    out.segments.push_back(seg);
    return true;
}

}  // namespace montage
