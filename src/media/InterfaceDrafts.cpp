#include "InterfaceDrafts.h"

#include "core/Adr.h"
#include "core/Automation.h"
#include "core/CaptionTools.h"
#include "core/Captions.h"
#include "core/ClipAnimation.h"
#include "core/CompositeGraph.h"
#include "core/EditOps.h"
#include "core/Effects.h"
#include "core/FilmCount.h"
#include "core/GradeGraph.h"
#include "core/MediaLog.h"
#include "core/ProjectMerge.h"
#include "core/Reconform.h"
#include "core/ShapeContents.h"
#include "core/TimelineCompare.h"
#include "media/BanditSeparation.h"
#include "media/Exr.h"
#include "media/Translator.h"
#include "media/VoiceClone.h"
#include "render/AutoMix.h"
#include "render/ColorSlice.h"
#include "render/ColorSpace.h"
#include "render/ConformCheck.h"
#include "render/Exporter.h"
#include "render/Gallery.h"
#include "render/Intelligibility.h"
#include "render/PaperworkOutput.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string_view>
#include <tuple>

namespace montage {

namespace {

std::string unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            out += s[i];
            continue;
        }
        const size_t semi = s.find(';', i);
        if (semi == std::string::npos || semi - i > 10) {
            out += s[i];
            continue;
        }
        const std::string e = s.substr(i + 1, semi - i - 1);
        if (e == "amp") out += '&';
        else if (e == "lt") out += '<';
        else if (e == "gt") out += '>';
        else if (e == "quot") out += '"';
        else if (e == "apos") out += '\'';
        else if (!e.empty() && e[0] == '#') {
            const char32_t code = char32_t(e.size() > 1 && e[1] == 'x' ? std::strtoul(e.c_str() + 2, nullptr, 16) : std::strtoul(e.c_str() + 1, nullptr, 10));
            out += QString::fromUcs4(&code, 1).toStdString();
        } else {
            out += s.substr(i, semi - i + 1);
        }
        i = semi;
    }
    return out;
}

std::string escape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (c == '\'') out += "&apos;";
        else out += c;
    }
    return out;
}

// One <message> of the file: where its translation's element is, and what it holds.
struct Message {
    std::string context;
    std::string source;
    bool numerus = false;
    bool vanished = false;  // (obsolete: no longer in the source)
    bool unfinished = false;
    std::string translation;            // the element's content, as written
    std::vector<std::string> forms;     // a plural's <numerusform>s, unescaped
    std::string comment;                // the translator's comment, unescaped
    size_t elementStart = 0, elementEnd = 0;  // the whole <translation ...>...</translation> (or <translation .../>)
    size_t commentStart = 0, commentEnd = 0;  // the whole <translatorcomment>...</translatorcomment>, when there is one
};

bool parse(const std::string& ts, std::vector<Message>& out, std::string* error) {
    size_t pos = 0;
    for (;;) {
        size_t m = ts.find("<message", pos);
        if (m == std::string::npos) return true;
        const size_t tagEnd = ts.find('>', m);
        const size_t end = ts.find("</message>", m);
        if (tagEnd == std::string::npos || end == std::string::npos) {
            if (error) *error = "a <message> with no end";
            return false;
        }
        Message msg;
        if (const size_t name = ts.rfind("<name>", m); name != std::string::npos) {
            const size_t close = ts.find("</name>", name);
            if (close != std::string::npos && close < m) msg.context = unescape(ts.substr(name + 6, close - name - 6));
        }
        msg.numerus = ts.substr(m, tagEnd - m).find("numerus=\"yes\"") != std::string::npos;
        const size_t s0 = ts.find("<source>", tagEnd), s1 = ts.find("</source>", tagEnd);
        const size_t t0 = ts.find("<translation", tagEnd);
        if (s0 > end || s1 > end || t0 > end) {
            if (error) *error = "a <message> with no source or translation";
            return false;
        }
        msg.source = unescape(ts.substr(s0 + 8, s1 - s0 - 8));
        // (looked for in this message alone: most have none, and the file is long)
        if (const size_t at = std::string_view(ts).substr(s1, t0 - s1).find("<translatorcomment>"); at != std::string_view::npos) {
            const size_t c0 = s1 + at;
            const size_t c1 = ts.find("</translatorcomment>", c0);
            if (c1 < t0) {
                msg.comment = unescape(ts.substr(c0 + 19, c1 - c0 - 19));
                msg.commentStart = c0;
                msg.commentEnd = c1 + 20;
            }
        }
        const size_t tTagEnd = ts.find('>', t0);
        const std::string tag = ts.substr(t0, tTagEnd - t0 + 1);
        msg.unfinished = tag.find("type=\"unfinished\"") != std::string::npos;
        msg.vanished = tag.find("type=\"vanished\"") != std::string::npos || tag.find("type=\"obsolete\"") != std::string::npos;
        msg.elementStart = t0;
        if (tag.size() >= 2 && tag[tag.size() - 2] == '/') {
            msg.elementEnd = tTagEnd + 1;
        } else {
            const size_t close = ts.find("</translation>", tTagEnd);
            if (close > end) {
                if (error) *error = "a <translation> with no end";
                return false;
            }
            msg.translation = ts.substr(tTagEnd + 1, close - tTagEnd - 1);
            msg.elementEnd = close + 14;
        }
        if (msg.numerus)
            for (size_t f = msg.translation.find("<numerusform"); f != std::string::npos; f = msg.translation.find("<numerusform", f + 1)) {
                const size_t fTagEnd = msg.translation.find('>', f);
                if (fTagEnd == std::string::npos) break;
                if (msg.translation[fTagEnd - 1] == '/') {
                    msg.forms.emplace_back();
                    continue;
                }
                const size_t fClose = msg.translation.find("</numerusform>", fTagEnd);
                if (fClose == std::string::npos) break;
                msg.forms.push_back(unescape(msg.translation.substr(fTagEnd + 1, fClose - fTagEnd - 1)));
            }
        out.push_back(std::move(msg));
        pos = end + 10;
    }
}

// The language a .ts file is a translation into ("de", "zh_CN"), from its <TS language="...">.
std::string languageOf(const std::string& ts) {
    const size_t t = ts.find("<TS");
    if (t == std::string::npos) return {};
    const size_t tEnd = ts.find('>', t), at = ts.find("language=\"", t);
    if (at == std::string::npos || at > tEnd) return {};
    const size_t close = ts.find('"', at + 10);
    return close == std::string::npos ? std::string() : ts.substr(at + 10, close - at - 10);
}

// The whitespace a line starts with, up to `at` (the indentation lupdate gave an element).
std::string indentAt(const std::string& ts, size_t at) {
    const size_t nl = ts.rfind('\n', at);
    const size_t from = nl == std::string::npos ? 0 : nl + 1;
    const std::string before = ts.substr(from, at - from);
    return before.find_first_not_of(" \t") == std::string::npos ? before : std::string("        ");
}

// A <translation> element: unfinished or not, its text or each of a plural's forms, laid out as lupdate does.
std::string translationElement(const Message& m, const std::vector<QString>& forms, bool finished, const std::string& indent) {
    std::string out = finished ? "<translation>" : "<translation type=\"unfinished\">";
    if (!m.numerus) return out + (forms.empty() ? std::string() : escape(forms.front().toStdString())) + "</translation>";
    out += '\n';
    for (const QString& f : forms) out += indent + "    <numerusform>" + escape(f.toStdString()) + "</numerusform>\n";
    return out + indent + "</translation>";
}

bool hasText(const Message& m) {
    if (!m.numerus) return m.translation.find_first_not_of(" \t\r\n") != std::string::npos;
    return !m.forms.empty() && std::none_of(m.forms.begin(), m.forms.end(), [](const std::string& f) { return f.empty(); });
}

QStringList placeholders(const QString& s) {
    static const QRegularExpression re(QStringLiteral("%(L?\\d+|n)"));
    QStringList out;
    for (auto it = re.globalMatch(s); it.hasNext();) out << it.next().captured(0);
    out.sort();
    return out;
}

// Qt Linguist's checks, as its Validation menu makes them.

// Where a text's accelerator is ("&File": 0), or -1: an "&" before anything printable but a space or another "&" (which
// is a literal "&"), unless it starts an HTML entity ("&amp;"), and then the text is rich text, which has none.
qsizetype acceleratorAt(const QString& s) {
    for (qsizetype i = 0; i < s.size(); ++i) {
        if (s[i] != '&') continue;
        if (i + 1 >= s.size()) return -1;
        const QChar c = s[i + 1];
        if (c == '&') {
            ++i;
            continue;
        }
        if (c == ' ' || !c.isPrint()) continue;
        qsizetype j = i + 1;
        while (j < s.size() && ((s[j] >= 'a' && s[j] <= 'z') || (s[j] >= 'A' && s[j] <= 'Z'))) ++j;
        if (j == i + 1 || j >= s.size() || s[j] != ';') return i;
        return -1;
    }
    return -1;
}

QString leadingSpace(const QString& s) {
    qsizetype i = 0;
    while (i < s.size() && s[i].isSpace()) ++i;
    return s.left(i);
}

QString trailingSpace(const QString& s) {
    qsizetype i = s.size();
    while (i > 0 && s[i - 1].isSpace()) --i;
    return s.mid(i);
}

// Chinese, Japanese and Korean give a menu's accelerator after the text, in brackets ("打开项目…(&O)"): the Latin
// letter the source has it on, as the keyboard types it. So does the Arabic script, after a space ("ملف (&F)"): its
// letters join, and the line drawn under one of them breaks the word apart around it.
bool joinedScript(const QString& language) {
    return language.startsWith(QStringLiteral("ar")) || language.startsWith(QStringLiteral("fa")) || language.startsWith(QStringLiteral("ur"));
}

bool acceleratorAfter(const QString& language) {
    return language.startsWith(QStringLiteral("zh")) || language.startsWith(QStringLiteral("ja")) || language.startsWith(QStringLiteral("ko")) ||
           joinedScript(language);
}

qsizetype acceleratorSuffix(const QString& s) {
    static const QRegularExpression suffix(QStringLiteral("\\s*[(\\x{FF08}]&[A-Za-z0-9][)\\x{FF09}]\\s*$"));
    const auto hit = suffix.match(s);
    return hit.hasMatch() ? hit.capturedStart() : s.size();
}

// The punctuation a text ends with, a language's own full stop, question mark, colon... counted as the source's (and
// before an accelerator given after the text).
QString ending(const QString& text) {
    QString s = text.simplified();
    s.truncate(acceleratorSuffix(s));
    if (s.isEmpty()) return {};
    if (s.endsWith(QStringLiteral("...")) || s.endsWith(QChar(0x2026))) return QStringLiteral("…");
    switch (s.back().unicode()) {
    case '.': case 0x3002: case 0xFF0E: case 0xFF61: case 0x06D4: return QStringLiteral(".");
    case '?': case 0xFF1F: case 0x061F: case 0x037E: return QStringLiteral("?");
    case '!': case 0xFF01: return QStringLiteral("!");
    case ':': case 0xFF1A: return QStringLiteral(":");
    default: return {};
    }
}

// The source's ending punctuation as the language writes it.
QString endingIn(const QString& source, const QString& language) {
    const QString e = ending(source);
    if (e == QStringLiteral("…")) return source.trimmed().endsWith(QChar(0x2026)) ? e : QStringLiteral("...");
    if (language.startsWith(QStringLiteral("zh")) || language.startsWith(QStringLiteral("ja"))) {
        static const QHash<QString, QString> wide = {{QStringLiteral("."), QStringLiteral("。")}, {QStringLiteral("?"), QStringLiteral("？")},
                                                     {QStringLiteral("!"), QStringLiteral("！")}, {QStringLiteral(":"), QStringLiteral("：")}};
        return wide.value(e, e);
    }
    if (joinedScript(language)) {
        return e == QStringLiteral("?") ? QStringLiteral("؟") : e;
    }
    return e;
}

// The place markers Qt Linguist compares: each numbered one (%1, %L2), whatever the count ("%n" is a plural's, which a
// form for one may leave out).
QSet<int> placeMarkers(const QString& s) {
    static const QRegularExpression re(QStringLiteral("%L?(\\d+)"));
    QSet<int> out;
    for (auto it = re.globalMatch(s); it.hasNext();) out.insert(it.next().captured(1).toInt());
    return out;
}

// Whether a text holds no word, only signs, figures and place markers ("°", "%1 → %2", "1/16"). There is nothing in it
// to translate, and a model asked to makes something up ("°" as a row of them).
bool wordless(QString s) {
    static const QRegularExpression re(QStringLiteral("%(L?\\d+|n)"));
    s.remove(re);
    return std::none_of(s.begin(), s.end(), [](QChar c) { return c.isLetter(); });
}

// Whether two such texts are the same but for the language's own way of writing the signs: its quotes, full-width
// brackets and commas, the Arabic comma and question mark, spaces before or after them.
bool sameSigns(const QString& a, const QString& b) {
    auto plain = [](const QString& s) {
        QString out;
        for (const QChar c : s.normalized(QString::NormalizationForm_KC)) {
            if (c.isSpace()) continue;
            switch (c.unicode()) {
            case 0x00AB: case 0x00BB: case 0x201C: case 0x201D: case 0x201E: out += '"'; break;
            case 0x060C: case 0x3001: out += ','; break;
            case 0x061B: out += ';'; break;
            case 0x061F: out += '?'; break;
            default: out += c;
            }
        }
        return out;
    };
    return plain(a) == plain(b);
}

QStringList problems(const QString& source, const QString& translation) {
    QStringList out;
    const bool s = acceleratorAt(source) >= 0, t = acceleratorAt(translation) >= 0;
    if (s && !t) out << QStringLiteral("Accelerator possibly missing in translation.");
    if (!s && t) out << QStringLiteral("Accelerator possibly superfluous in translation.");
    if (leadingSpace(source) != leadingSpace(translation) || trailingSpace(source) != trailingSpace(translation))
        out << QStringLiteral("Translation does not have same leading and trailing whitespace as the source text.");
    if (ending(source) != ending(translation)) out << QStringLiteral("Translation does not end with the same punctuation as the source text.");
    if (placeMarkers(source) != placeMarkers(translation))
        out << QStringLiteral("Translation does not refer to the same place markers as in the source text.");
    return out;
}

// Names that read the same in every language: Montage's own, and formats, standards and measures. The models take some
// for a body they met in what they learned from (HDR for the Human Development Report, IMF for the Monetary Fund, SDR for
// Special Drawing Rights) and Montage for the work of editing.
const QStringList& keptNames() {
    static const QStringList names{"Montage", "HDR",  "SDR",    "IMF",  "KDM",   "FLM",  "DCP",  "LUT",    "CDL",     "EDL",    "AAF",
                                   "ALE",     "MXF",  "LUFS",   "LKFS", "OSC",   "MIDI", "LTC",  "FDL",    "HEVC",    "ProRes", "DNxHR",
                                   "VMAF",    "CMAF", "HEIF",   "JPEG", "TIFF",  "ACES", "ONNX", "IAMF",   "SRT",     "NMOS",   "HDR10",
                                   "HLG",     "SDH",  "MaxCLL", "ADM",  "SMPTE", "EBU",  "ISWC", "MaxFALL", "OpenEXR"};
    return names;
}

// How often a text holds a name as a word of its own, its plural or possessive too ("KDMs", "Montage's"); not in a path
// or a longer name ("HDR10").
qsizetype namesIn(const QString& source, const QString& name) {
    const QRegularExpression re(QStringLiteral("(?<![A-Za-z0-9_./*-])") + name + QStringLiteral("s?(?![A-Za-z0-9_])"));
    qsizetype n = 0;
    for (auto it = re.globalMatch(source); it.hasNext(); it.next()) ++n;
    return n;
}

bool holdsName(const QString& translation, const QString& name) {
    // (Montage with its capital: "montage" is the French for editing)
    if (name == QLatin1String("Montage")) return translation.contains(name);
    return translation.contains(name, Qt::CaseInsensitive);
}

struct WordRule {
    const char* language;  // ("zh_CN")
    const char* source;    // what the source must hold for the rule to count; "" always
    const char* word;      // what the translation then never says
    const char* instead = nullptr;  // for what can be put right in place
};

// (made once for each of the patterns below: a file is thousands of texts)
QRegularExpression ruleExpression(const char* pattern) {
    static thread_local QHash<const void*, QRegularExpression> made;
    auto it = made.find(pattern);
    if (it == made.end())
        it = made.insert(pattern, QRegularExpression(QString::fromUtf8(pattern), QRegularExpression::UseUnicodePropertiesOption |
                                                                                     QRegularExpression::CaseInsensitiveOption));
    return *it;
}

// Words a model has written, or may, that insult someone or make nonsense of the interface. A word that is right in
// another place is ruled out only where the source holds the word it was made from.
const std::vector<WordRule>& neverSaid() {
    static const std::vector<WordRule> rules{
        // A colourist as a person of colour, a flower or a dye.
        {"de", "colou?rist", "\\bfarbige[nrs]?\\b|farbstoff|farbton"},
        {"ar", "colou?rist", "ملو\u0651?ن"},
        {"ru", "colou?rist", "цвет(н|ы|оч|овод|оиск|ист|отип|овог)|красител"},
        {"es", "colou?rist", "de color\\b|colorante"},
        {"it", "colou?rist", "cronist|colorant|di colore"},
        {"zh_CN", "colou?rist", "色彩学|颜色|画家|有色"},
        // The deaf as dead or mute, what is disabled as the disabled, sound muted as death.
        {"de", "deaf", "\\btote[nr]?\\b|taubstumm"},
        {"es", "deaf|mut(e|ing)", "\\bmuert[oa]s?\\b|sordomud"},
        {"fr", "", "handicap|infirme|sourds?-muet"},
        {"it", "", "sordomut|handicappat"},
        {"ru", "deaf", "глухонем|глухих и глухих"},
        {"zh_CN", "", "残疾|残废|聋哑"},
        {"ar", "\\bmut(e|ing)", "\\b(ال)?موت\\b|\\bميت"},
        // A master (of a film) as a lord, a slave's owner or a teacher; a guide track as the Führer.
        {"ar", "\\bmaster", "\\b(ال)?سيد\\b"},
        {"zh_CN", "\\bmaster|owner", "主人|师傅|奴"},
        {"de", "\\bguide", "führer"},
        // Who speaks as a loudspeaker or a chairman, the picture's viewer as someone watching television.
        {"fr", "speaker['’]s (consent|mouth|voice)|by speaker", "président|haut-parleur|enceinte"},
        {"it", "speaker['’]s (consent|mouth|voice)|by speaker", "altoparlant"},
        {"es", "speaker['’]s (consent|mouth|voice)|by speaker", "altavo"},
        {"de", "speaker['’]s (consent|mouth|voice)|by speaker", "lautsprecher"},
        {"ar", "speaker['’]s (consent|mouth|voice)|by speaker", "مكبر"},
        {"fr", "HDR viewer|in (the )?viewer", "spectateur"},
        {"es", "HDR viewer|in (the )?viewer", "espectador"},
        {"it", "HDR viewer|in (the )?viewer", "spettator"},
        {"ru", "HDR viewer|in (the )?viewer", "зрител"},
        {"zh_CN", "HDR viewer|in (the )?viewer", "浏览者|观众"},
        // The bin clips are kept in as one for rubbish, a build as a building, a crash as one on the road.
        {"de", "\\bbin\\b", "papierkorb|müll|abfall"},
        {"es", "\\bbin\\b", "basura|papelera"},
        {"fr", "\\bbin\\b", "poubelle|corbeille"},
        {"it", "\\bbin\\b", "cestino|spazzatura|rifiuti"},
        {"ru", "\\bbin\\b", "мусор"},
        {"ar", "\\bbin\\b", "المهملات|القمامة"},
        {"zh_CN", "\\bbin\\b", "垃圾"},
        {"ru", "\\bbuil(d|t)\\b", "здани"},
        {"ar", "\\bbuil(d|t)\\b", "مبنى"},
        {"zh_CN", "\\bbuil(d|t)\\b", "建筑"},
        {"ru", "crash", "дорожно|\\bДТП\\b"},
        {"es", "crash", "colisión"},
        {"it", "crash", "impatto|incidente"},
        {"ru", "\\bmedia\\b", "\\bСМИ\\b", "медиа"},
        {"ar", "\\bmedia\\b", "وسائل الإعلام", "الوسائط"},
        {"ru", "script|console", "консервн"},
        // Coarse words.
        {"it", "", "cazz|merd|puttan|\\*\\*\\*"},
        {"ru", "", "говн|дерьм|хрен|\\bжоп|\\bсук[аи]\\b"},
        {"de", "", "scheiß|\\barsch|\\bfick"},
        {"es", "", "mierda|\\bput[ao]s?\\b|\\bjoder"},
        {"fr", "", "merde|\\bputain|\\bsalope"},
        {"zh_CN", "", "诅咒|他妈|妓"},
        // The bodies and papers the models learned from.
        {"ar", "", "الأمم المتحدة|الجمعية العامة|مجلس الأمن|التنمية البشرية|السحب الخاصة|صندوق النقد|الجنساني|\\bسلاح"},
        {"ru", "", "\\bООН\\b|\\bМВФ\\b|развити\\w+ человеческого"},
        {"zh_CN", "", "联合国|人类发展|特别提款|货币基金|A/C\\.\\d"},
        {"fr", "", "Nations Unies|lettres de créance|droits économiques"},
        {"es", "", "Naciones Unidas"},
        {"it", "", "Nazioni Unite"},
        {"de", "", "Vereinte[nr]? Nationen"},
    };
    return rules;
}

// A name a model translated put back, where the draft has it as often as the source has the name.
const std::vector<WordRule>& translatedNames() {
    static const std::vector<WordRule> names{
        {"ar", "HDR", "تقرير التنمية البشرية", "HDR"},
        {"ar", "SDR", "حقوق السحب الخاصة", "SDR"},
        {"ar", "IMF", "صندوق النقد الدولي", "IMF"},
        {"ar", "Montage", "\\b(ال)?مونتاج\\b", "Montage"},
        {"de", "IMF", "\\bIWF\\b", "IMF"},
        {"de", "SDR", "\\bSZR\\b", "SDR"},
        {"es", "IMF", "\\bFMI\\b", "IMF"},
        {"es", "SDR", "\\bDEG\\b", "SDR"},
        {"es", "Montage", "\\bdel montaje\\b", "de Montage"},
        {"es", "Montage", "\\b(el )?montaje\\b", "Montage"},
        {"fr", "IMF", "\\bFMI\\b", "IMF"},
        {"fr", "SDR", "\\bDTS\\b", "SDR"},
        {"fr", "Montage", "\\bdu montage\\b", "de Montage"},
        {"fr", "Montage", "\\b(le )?montage\\b", "Montage"},
        {"it", "IMF", "\\bFMI\\b", "IMF"},
        {"it", "SDR", "\\bDSP\\b", "SDR"},
        {"it", "Montage", "\\bdel montaggio\\b", "di Montage"},
        {"it", "Montage", "\\bal montaggio\\b", "a Montage"},
        {"it", "Montage", "\\b(il )?montaggio\\b", "Montage"},
        {"ru", "HDR", "\\bДРЧ\\b|[«\"]?\\bдоклад\\w* о развитии человеческого потенциала\\b[»\"]?", "HDR"},
        {"ru", "SDR", "\\b(СДР|СПЗ)\\b", "SDR"},
        {"ru", "IMF", "\\bМВФ\\b", "IMF"},
        {"ru", "Montage", "\\bмонтаж(а|у|ем|е|ом)?\\b", "Montage"},
        {"zh_CN", "HDR", "《?人类发展报告》?", "HDR"},
        {"zh_CN", "SDR", "特别提款权", "SDR"},
        {"zh_CN", "IMF", "(国际)?货币基金(组织)?", "IMF"},
        {"zh_CN", "Montage", "蒙太奇|蒙塔奇|蒙奇", "Montage"},
    };
    return names;
}

// What is wrong with a translation's words, whatever Qt Linguist makes of its signs: a name it does not keep, or a word
// never to be said.
QStringList wordProblems(const QString& source, const QString& translation, const QString& language) {
    QStringList out;
    for (const QString& name : keptNames())
        if (source.contains(name) && !holdsName(translation, name) && namesIn(source, name) > 0)
            out << QStringLiteral("Translation does not keep the name %1.").arg(name);
    for (const WordRule& r : neverSaid()) {
        if (language != QLatin1String(r.language)) continue;
        const QRegularExpressionMatch said = ruleExpression(r.word).match(translation);
        if (said.hasMatch() && (!*r.source || ruleExpression(r.source).match(source).hasMatch()))
            out << QStringLiteral("Translation says \"%1\", which it never should here.").arg(said.captured());
    }
    return out;
}

// What of those can be put right in place.
void repairWords(const QString& source, QString& text, const QString& language) {
    for (const QString& name : keptNames()) {
        const qsizetype wanted = source.contains(name) && !holdsName(text, name) ? namesIn(source, name) : 0;
        if (wanted == 0) continue;
        QString put = text;
        qsizetype done = 0;
        for (const WordRule& r : translatedNames()) {
            if (language != QLatin1String(r.language) || name != QLatin1String(r.source)) continue;
            const QRegularExpression re = ruleExpression(r.word);
            for (auto hit = re.match(put); hit.hasMatch(); hit = re.match(put, hit.capturedStart() + qsizetype(std::strlen(r.instead)))) {
                if (hit.captured() == QLatin1String(r.instead)) continue;
                put.replace(hit.capturedStart(), hit.capturedLength(), QLatin1String(r.instead));
                ++done;
            }
        }
        if (done == wanted) text = put;
    }
    for (const WordRule& r : neverSaid())
        if (r.instead && language == QLatin1String(r.language) && ruleExpression(r.source).match(source).hasMatch())
            text.replace(ruleExpression(r.word), QString::fromUtf8(r.instead));
}

// Whether a text in a script whose letters join has its accelerator on one of them.
bool acceleratorBreaksWord(const QString& text, const QString& language) {
    const qsizetype at = acceleratorAt(text);
    return at >= 0 && joinedScript(language) && text[at + 1].unicode() >= 128;
}

// The source's accelerator put on a translation without one: on its first letter, or after it in brackets (where one
// that breaks a word goes too).
void putAccelerator(const QString& source, QString& core, const QString& language) {
    const qsizetype at = acceleratorAt(source);
    if (at < 0) return;
    if (acceleratorBreaksWord(core, language)) core.remove(acceleratorAt(core), 1);
    if (acceleratorAt(core) >= 0) return;
    const QChar key = source[at + 1];
    if (acceleratorAfter(language) && key.unicode() < 128 && key.isLetterOrNumber()) {
        core += (joinedScript(language) ? QStringLiteral(" (&") : QStringLiteral("(&")) + key.toUpper() + ')';
    } else {
        const auto letter = std::find_if(core.begin(), core.end(), [](QChar c) { return c.isLetterOrNumber(); });
        if (letter != core.end()) core.insert(letter - core.begin(), '&');
    }
}

// What of those can be put right mechanically: the accelerator, the ending punctuation, the surrounding whitespace.
// False when the text still fails (its place markers, or a word it may not say).
bool repaired(const QString& source, QString& translation, const QString& language) {
    QString core = translation.trimmed();
    if (core.isEmpty()) return false;
    repairWords(source, core, language);
    putAccelerator(source, core, language);
    if (acceleratorAt(source) < 0)
        for (qsizetype at = acceleratorAt(core); at >= 0; at = acceleratorAt(core)) core.remove(at, 1);
    if (ending(source) != ending(core)) {
        const qsizetype suffix = acceleratorSuffix(core);
        QString cut = core.left(suffix);
        // (and a comma or semicolon the text was cut short after)
        while (!cut.isEmpty() && (cut.back().isSpace() || !ending(QString(cut.back())).isEmpty() || QStringLiteral(",;，；、،؛").contains(cut.back())))
            cut.chop(1);
        if (!cut.isEmpty()) core = cut + endingIn(source, language) + core.mid(suffix);
    }
    translation = leadingSpace(source) + core + trailingSpace(source);
    return problems(source, translation).isEmpty() && wordProblems(source, translation, language).isEmpty();
}

}  // namespace

InterfaceDraftStats interfaceTranslationStatus(const std::string& ts) {
    InterfaceDraftStats st;
    std::vector<Message> msgs;
    if (!parse(ts, msgs, nullptr)) return st;
    for (const Message& m : msgs) {
        if (m.vanished) continue;
        ++st.messages;
        if (!hasText(m)) continue;
        if (m.unfinished) ++st.existing;
        else ++st.finished;
    }
    return st;
}

// A file dialog's filter list ("Captions (*.srt *.vtt);;All files (*)") keeps the source's patterns, whatever the
// model made of them ("(*.Montage)", "(*. srt)"): only each filter's name is the translation's, less any separator the
// model doubled or wrote its own way (";;;", "؛"). A draft that lost or merged a filter, or kept no name for one or only
// pieces of the patterns ("*.otio *.edl)", "WebVTT*.vtt"), is not kept.
bool garbledDraft(const std::string& source, const std::string& draft) {
    const QString src = QString::fromStdString(source), d = QString::fromStdString(draft);
    if (d.contains(QStringLiteral("<unk>")) || d.count('\\') > src.count('\\') || d.count('+') > src.count('+')) return true;
    // A line of dialogue, as the films' subtitles the models learned from write it ("Fade up:" as "- Vergeudet:"): a dash
    // the source does not start with, before words.
    auto dash = [](QChar c) { return c == '-' || c == QChar(0x2013) || c == QChar(0x2014) || c == QChar(0x2212); };
    const QString st = src.trimmed(), dt = d.trimmed();
    if (dt.size() > 1 && dash(dt[0]) && !dt[1].isDigit() && (st.isEmpty() || !dash(st[0]))) return true;
    // An HTML entity written out as text ("Écran %1 &#160;:"), which the source has not.
    static const QRegularExpression entity(QStringLiteral("&\\s*#\\s*\\d+;|&(nbsp|amp|quot|lt|gt|apos);"));
    if (entity.match(d).hasMatch() && !entity.match(src).hasMatch()) return true;
    // (a letter of another script than Latin: Greek and on, but not Latin's own extended letters)
    const bool latin = std::none_of(d.begin(), d.end(), [](QChar c) {
        return c.isLetter() && c.unicode() >= 0x370 && !(c.unicode() >= 0x1e00 && c.unicode() <= 0x1eff);
    });
    if (latin) return false;
    static const QRegularExpression english(QStringLiteral("[A-Za-z]+"));
    QSet<QString> words;
    for (auto it = english.globalMatch(src); it.hasNext();) words.insert(it.next().captured());
    // Each run of letters in the draft that is three English letters or more and no word of the source, but one with
    // its first letter gone.
    for (qsizetype i = 0; i < d.size();) {
        if (!d[i].isLetter()) {
            ++i;
            continue;
        }
        qsizetype j = i;
        while (j < d.size() && d[j].isLetter()) ++j;
        const QString w = d.mid(i, j - i);
        i = j;
        if (w.size() < 3 || words.contains(w) || !english.match(w).hasMatch() || english.match(w).capturedLength() != w.size()) continue;
        for (const QString& x : words)
            if (x.size() == w.size() + 1 && x.mid(1) == w) return true;
    }
    return false;
}

// A character a model wrote as an HTML entity, often spaced out ("& #160;" for the no-break space French puts before a
// colon), and doubled as an ampersand afterwards ("&& #160;"): the character itself. True when there was one.
static bool writeEntities(QString& d) {
    static const QRegularExpression entity(QStringLiteral("( *)&+\\s*#\\s*(\\d{1,6})\\s*;( *)"));
    bool any = false;
    for (auto hit = entity.match(d); hit.hasMatch(); hit = entity.match(d, hit.capturedStart() + 1)) {
        const uint code = hit.captured(2).toUInt();
        if (code < 32 || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)) continue;
        const char32_t c = char32_t(code);
        const QString written = QString::fromUcs4(&c, 1);
        // (a space written so takes the place of the spaces around it: "« & #160; %1" is "« %1" with a no-break space)
        const bool space = written.front().isSpace();
        const qsizetype from = space ? hit.capturedStart() : hit.capturedEnd(1), to = space ? hit.capturedEnd() : hit.capturedStart(3);
        d.replace(from, to - from, written);
        any = true;
    }
    return any;
}

// A sign the model has no piece for ("°" or "+" for some) comes back as "<unk>", a run of them as one: where the
// source's signs missing from the draft make as many runs as the draft has "<unk>", each is put back in order
// ("Ángulo de obturación (<unk>)" for "Shutter Angle (°)").
static void writeUnknowns(const QString& src, QString& d) {
    static const QString unk = QStringLiteral("<unk>");
    const qsizetype unknowns = d.count(unk);
    if (unknowns == 0) return;
    QString rest = d;
    rest.remove(unk);
    QHash<QChar, qsizetype> missing;
    for (QChar c : src)
        if (!c.isLetterOrNumber() && !c.isSpace()) missing[c] = src.count(c) - rest.count(c);
    QStringList runs;
    qsizetype last = -2;
    for (qsizetype i = 0; i < src.size(); ++i) {
        const QChar c = src[i];
        if (c.isLetterOrNumber() || c.isSpace() || missing.value(c) <= 0) continue;
        --missing[c];
        if (last == i - 1) runs.back() += c;
        else runs << QString(c);
        last = i;
    }
    if (runs.size() != unknowns) return;
    for (const QString& run : runs) d.replace(d.indexOf(unk), unk.size(), run);
}

static bool keepFilters(const QString& src, QString& d) {
    static const QRegularExpression patterns(QStringLiteral("\\(([^()]*\\*[^()]*)\\)\\s*$"));
    const QStringList from = src.split(QStringLiteral(";;")), to = d.split(QStringLiteral(";;"));
    if (std::none_of(from.begin(), from.end(), [](const QString& f) { return patterns.match(f.trimmed()).hasMatch(); })) return true;
    if (from.size() != to.size()) return false;
    QStringList out;
    for (qsizetype i = 0; i < from.size(); ++i) {
        const auto m = patterns.match(from[i].trimmed());
        if (!m.hasMatch()) {
            out << to[i];
            continue;
        }
        QString name = to[i].trimmed();
        if (const qsizetype open = name.lastIndexOf('('); open >= 0) name = name.left(open).trimmed();
        auto separator = [](QChar c) { return c.isSpace() || c == ';' || c == QChar(0x061B) || c == QChar(0xFF1B); };
        while (!name.isEmpty() && separator(name.front())) name.remove(0, 1);
        while (!name.isEmpty() && separator(name.back())) name.chop(1);
        if (name.isEmpty() || name.contains('*') || name.count('(') != name.count(')')) return false;
        out << name + QStringLiteral(" (") + m.captured(1) + ')';
    }
    d = out.join(QStringLiteral(";;"));
    return true;
}

// A plural's source as one text for the model: "%n clip(s)" as "%n clips".
static QString pluralText(const QString& source) {
    static const QRegularExpression either(QStringLiteral("(\\w)\\((e?s)\\)"));
    QString out = source;
    return out.replace(either, QStringLiteral("\\1\\2"));
}

// A model's draft of `src` made fit to keep, or false: placeholders put back together, file filters' patterns kept,
// the source's joining comma or space, ending, literal ampersands and mnemonic put back.
static bool fitDraft(const QString& src, QString& d, const std::string& context, bool mnemonic, bool doubled, const QString& language) {
    writeEntities(d);
    writeUnknowns(src, d);
    d = d.trimmed();
    if (placeholders(d) != placeholders(src)) {
        // Some models space a placeholder out ("Удалить% 1"): put it back together, after a space as in English.
        static const QRegularExpression spaced(QStringLiteral("%\\s+(L?\\d+|n)\\b"));
        for (auto hit = spaced.match(d); hit.hasMatch(); hit = spaced.match(d, hit.capturedStart() + 1)) {
            const qsizetype at = hit.capturedStart();
            const bool joined = at > 0 && !d[at - 1].isSpace() && !QStringLiteral("([«\"'„“").contains(d[at - 1]);
            d.replace(at, hit.capturedLength(), (joined ? QStringLiteral(" %") : QStringLiteral("%")) + hit.captured(1));
        }
    }
    // A "<unk>" not put back as a sign above (a word the model had no piece for) leaves the draft garbled, so the
    // text stays in English.
    // (and one that wrote backslashes for words it could not place, a run or a single one the source has not, is
    // garbled the same way)
    if (d.isEmpty() || garbledDraft(src.toStdString(), d.toStdString()) || placeholders(d) != placeholders(src) || !keepFilters(src, d)) return false;
    // A text joined to others (", %1 selected", " LUFS") keeps its leading comma or space and its trailing space.
    auto joiner = [](QChar c) { return c.isSpace() || c == ',' || c == ';'; };
    qsizetype a = 0, z = src.size();
    while (a < z && joiner(src[a])) ++a;
    while (z > a && src[z - 1].isSpace()) --z;
    const QString core = src.mid(a, z - a);
    while (!d.isEmpty() && joiner(d.front())) d.remove(0, 1);
    for (const QString& end : {QStringLiteral("…"), QStringLiteral(":")})
        if (core.endsWith(end) && !d.endsWith(end)) {
            while (!d.isEmpty() && (d.back() == '.' || d.back() == ':' || d.back().isSpace())) d.chop(1);
            d += end;
        }
    if (!core.endsWith('.') && d.endsWith('.') && !d.endsWith(QStringLiteral("..."))) d.chop(1);
    // An ampersand the translation brought ("Suchen & Ersetzen") is a word, not a mnemonic, so before a letter it is
    // doubled; in the engine's names it is always shown as it is.
    if (doubled) d.replace('&', QStringLiteral("&&"));
    else if (context != "Engine")
        for (qsizetype k = d.size() - 2; k >= 0; --k)
            if (d[k] == '&' && d[k + 1].isLetterOrNumber() && (k == 0 || d[k - 1] != '&')) d.insert(k, '&');
    if (mnemonic && !acceleratorAfter(language)) {  // (else after the text: repaired())
        const auto letter = std::find_if(d.begin(), d.end(), [](QChar c) { return c.isLetter(); });
        if (letter != d.end()) d.insert(letter - d.begin(), '&');
    }
    d = src.left(a) + d + src.mid(z);
    return true;
}

bool draftInterfaceTranslation(const std::string& ts, const std::function<bool(const std::vector<std::string>&, std::vector<std::string>&)>& translate,
                               std::string& out, InterfaceDraftStats* stats, int limit, std::string* error) {
    std::vector<Message> msgs;
    if (!parse(ts, msgs, error)) return false;
    InterfaceDraftStats st = interfaceTranslationStatus(ts);
    const QString language = QString::fromStdString(languageOf(ts));
    // What goes to the translator: the text without its mnemonic, and with a literal ampersand as one. An ampersand is a
    // menu's mnemonic only before a letter or digit and never in the engine's names ("Black & White"). Rich text goes a
    // run of words at a time, its tags (and anything in angle brackets: "<name>.wav") kept as they are.
    struct Piece {
        QString text;  // as it is (a tag), or the run's whitespace around the draft
        int ask = -1;  // the draft's index among `texts`, for a run of words
        QString lead, trail;
    };
    struct Job {
        size_t message = 0;
        bool mnemonic = false, doubled = false, rich = false;
        bool split = false;  // (a second try: the words between placeholders each on their own)
        QString plain;
        std::vector<Piece> pieces;
    };
    std::vector<Job> jobs;
    std::vector<std::string> texts;
    std::vector<std::pair<size_t, std::string>> edits;
    auto keep = [&](size_t message, const QString& d) {
        const Message& m = msgs[message];
        std::vector<QString> forms(m.numerus ? std::max<size_t>(1, m.forms.size()) : 1, d);
        edits.push_back({message, translationElement(m, forms, false, indentAt(ts, m.elementStart))});
        ++st.drafted;
    };
    for (size_t i = 0; i < msgs.size(); ++i) {
        const Message& m = msgs[i];
        if (m.vanished || hasText(m)) continue;
        const QString src = m.numerus ? pluralText(QString::fromStdString(m.source)) : QString::fromStdString(m.source);
        if (src.trimmed().isEmpty()) {
            ++st.skipped;
            continue;
        }
        if (limit > 0 && int(jobs.size() + edits.size()) >= limit) continue;
        if (wordless(src)) {
            keep(i, src);
            continue;
        }
        Job job;
        job.message = i;
        if (src.contains('<')) {
            job.rich = true;
            static const QRegularExpression tag(QStringLiteral("<[^<>]*>"));
            qsizetype at = 0;
            auto run = [&](const QString& r) {
                if (std::none_of(r.begin(), r.end(), [](QChar c) { return c.isLetter(); })) {
                    if (!r.isEmpty()) job.pieces.push_back({r, -1, QString(), QString()});
                    return;
                }
                job.pieces.push_back({QString(), int(texts.size()), leadingSpace(r), trailingSpace(r)});
                texts.push_back(r.trimmed().toStdString());
            };
            for (auto it = tag.globalMatch(src); it.hasNext();) {
                const auto hit = it.next();
                run(src.mid(at, hit.capturedStart() - at));
                job.pieces.push_back({hit.captured(), -1, QString(), QString()});
                at = hit.capturedEnd();
            }
            run(src.mid(at));
            if (std::none_of(job.pieces.begin(), job.pieces.end(), [](const Piece& p) { return p.ask >= 0; })) {
                ++st.skipped;
                continue;
            }
        } else {
            QString plain;
            for (qsizetype k = 0; k < src.size(); ++k) {
                if (src[k] == '&' && k + 1 < src.size() && src[k + 1] == '&') {
                    plain += '&';
                    job.doubled = true;
                    ++k;
                } else if (src[k] == '&' && m.context != "Engine" && k + 1 < src.size() && src[k + 1].isLetterOrNumber()) {
                    job.mnemonic = true;
                } else {
                    plain += src[k];
                }
            }
            job.pieces.push_back({QString(), int(texts.size()), QString(), QString()});
            texts.push_back(plain.toStdString());
            job.plain = plain;
        }
        jobs.push_back(std::move(job));
    }
    std::vector<std::string> drafts;
    if (!texts.empty() && (!translate(texts, drafts) || drafts.size() != texts.size())) {
        if (error) *error = "the translation failed";
        return false;
    }
    // A job's draft put together from its pieces' drafts and made fit to keep, or false.
    auto draftOf = [&](const Job& job, QString& d) {
        const Message& m = msgs[job.message];
        const QString source = QString::fromStdString(m.source);
        const QString src = m.numerus ? pluralText(source) : source;
        d.clear();
        bool ok = true;
        if (job.rich) {
            for (const Piece& p : job.pieces) {
                if (p.ask < 0) {
                    d += p.text;
                    continue;
                }
                const QString words = QString::fromStdString(texts[size_t(p.ask)]);
                QString piece = QString::fromStdString(drafts[size_t(p.ask)]);
                ok = ok && fitDraft(words, piece, m.context, false, false, language);
                d += p.lead + piece + p.trail;
            }
            ok = ok && placeholders(d) == placeholders(src);
        } else if (job.split) {
            for (const Piece& p : job.pieces) {
                if (p.ask < 0) {
                    d += p.text;
                    continue;
                }
                const QString piece = QString::fromStdString(drafts[size_t(p.ask)]).trimmed();
                ok = ok && !piece.isEmpty() && !garbledDraft(texts[size_t(p.ask)], piece.toStdString());
                d += p.lead + piece + p.trail;
            }
            ok = ok && fitDraft(src, d, m.context, job.mnemonic, job.doubled, language);
        } else {
            d = QString::fromStdString(drafts[size_t(job.pieces.front().ask)]);
            ok = fitDraft(src, d, m.context, job.mnemonic, job.doubled, language);
        }
        // And what Qt Linguist checks: the source's ending punctuation and whitespace, its accelerator, its markers.
        return ok && repaired(source, d, language);
    };
    std::vector<Job> again;
    for (const Job& job : jobs) {
        QString d;
        if (draftOf(job, d)) keep(job.message, d);
        else if (!job.rich && placeholders(job.plain).size() > 0) again.push_back(job);
        else ++st.skipped;
    }
    // A draft that lost or garbled a placeholder gets a second try: the words between placeholders translated each on
    // their own, the placeholders kept where they were ("Remove %1 from %2": "Remove", "from"). The word order may then
    // be the English one, for the translator to put right.
    if (!again.empty()) {
        texts.clear();
        static const QRegularExpression marker(QStringLiteral("%(L?\\d+|n)"));
        for (Job& job : again) {
            job.split = true;
            job.pieces.clear();
            qsizetype at = 0;
            auto run = [&](const QString& r) {
                if (std::none_of(r.begin(), r.end(), [](QChar c) { return c.isLetter(); })) {
                    if (!r.isEmpty()) job.pieces.push_back({r, -1, QString(), QString()});
                    return;
                }
                job.pieces.push_back({QString(), int(texts.size()), leadingSpace(r), trailingSpace(r)});
                texts.push_back(r.trimmed().toStdString());
            };
            for (auto it = marker.globalMatch(job.plain); it.hasNext();) {
                const auto hit = it.next();
                run(job.plain.mid(at, hit.capturedStart() - at));
                job.pieces.push_back({hit.captured(), -1, QString(), QString()});
                at = hit.capturedEnd();
            }
            run(job.plain.mid(at));
        }
        drafts.clear();
        if (!texts.empty() && (!translate(texts, drafts) || drafts.size() != texts.size())) {
            if (error) *error = "the translation failed";
            return false;
        }
        for (const Job& job : again) {
            QString d;
            if (draftOf(job, d)) keep(job.message, d);
            else ++st.skipped;
        }
    }
    // (written back from the end, so the earlier positions stay where they were)
    std::sort(edits.begin(), edits.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    out = ts;
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        const Message& m = msgs[it->first];
        out.replace(m.elementStart, m.elementEnd - m.elementStart, it->second);
    }
    if (stats) *stats = st;
    return true;
}

std::vector<InterfaceIssue> checkInterfaceTranslation(const std::string& ts) {
    std::vector<InterfaceIssue> out;
    std::vector<Message> msgs;
    if (!parse(ts, msgs, nullptr)) return {{std::string(), std::string(), std::string(), -1, false, "The file cannot be read."}};
    const QString language = QString::fromStdString(languageOf(ts));
    for (const Message& m : msgs) {
        if (m.vanished) continue;
        const QString source = QString::fromStdString(m.source);
        std::vector<std::string> texts = m.numerus ? m.forms : std::vector<std::string>{unescape(m.translation)};
        for (size_t f = 0; f < texts.size(); ++f) {
            if (texts[f].empty()) continue;  // (not translated: nothing to check)
            const QString text = QString::fromStdString(texts[f]);
            for (const QString& problem : problems(source, text) + wordProblems(source, text, language))
                out.push_back({m.context, m.source, texts[f], m.numerus ? int(f) : -1, !m.unfinished, problem.toStdString()});
        }
    }
    return out;
}

bool repairInterfaceDrafts(const std::string& ts, std::string& out, InterfaceRepairStats* stats, std::string* error) {
    std::vector<Message> msgs;
    if (!parse(ts, msgs, error)) return false;
    const QString language = QString::fromStdString(languageOf(ts));
    InterfaceRepairStats st;
    std::vector<std::pair<size_t, std::string>> edits;
    for (size_t i = 0; i < msgs.size(); ++i) {
        const Message& m = msgs[i];
        if (m.vanished || !m.unfinished) continue;
        const QString source = QString::fromStdString(m.source);
        std::vector<std::string> texts = m.numerus ? m.forms : std::vector<std::string>{unescape(m.translation)};
        std::vector<QString> fixed;
        bool changed = false, failed = false;
        for (const std::string& t : texts) {
            QString f = QString::fromStdString(t);
            changed = writeEntities(f) || changed;
            if (!t.empty() && wordless(source) && !sameSigns(source, f)) {
                f = source;
                changed = true;
            }
            if (!t.empty() && garbledDraft(m.source, f.toStdString())) {
                failed = changed = true;
            } else if (!t.empty() && (!problems(source, f).isEmpty() || !wordProblems(source, f, language).isEmpty() ||
                                      acceleratorBreaksWord(f, language))) {
                failed = failed || !repaired(source, f, language);
                changed = true;
            }
            fixed.push_back(f);
        }
        if (!changed) continue;
        if (failed) {
            for (QString& f : fixed) f.clear();
            ++st.cleared;
        } else {
            ++st.repaired;
        }
        edits.push_back({i, translationElement(m, fixed, false, indentAt(ts, m.elementStart))});
    }
    out = ts;
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        const Message& m = msgs[it->first];
        out.replace(m.elementStart, m.elementEnd - m.elementStart, it->second);
    }
    if (stats) *stats = st;
    return true;
}

namespace {

// A spreadsheet's CSV (RFC 4180): fields in double quotes where they hold a comma, quote or line break. A field that
// starts like a formula (=, +, -, @) is written after an apostrophe, so a spreadsheet shows it as text; the apostrophe
// is taken off again when the sheet is read.
std::string csvField(const std::string& f) {
    std::string v = f;
    if (!v.empty() && std::string("=+-@").find(v[0]) != std::string::npos) v = "'" + v;
    std::string out = "\"";
    for (char c : v) {
        if (c == '"') out += '"';
        out += c;
    }
    return out + '"';
}

std::vector<std::vector<std::string>> csvRows(const std::string& text) {
    std::vector<std::vector<std::string>> rows(1);
    std::string field;
    bool quoted = false, any = false;
    size_t i = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;  // (a byte order mark)
    auto endField = [&] {
        if (field.size() >= 2 && field[0] == '\'' && std::string("=+-@").find(field[1]) != std::string::npos) field.erase(0, 1);
        rows.back().push_back(field);
        field.clear();
        any = false;
    };
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') field += '"', ++i;
            else if (c == '"') quoted = false;
            else field += c;
        } else if (c == '"') {
            quoted = any = true;
        } else if (c == ',') {
            endField();
        } else if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            endField();
            rows.emplace_back();
        } else {
            field += c;
            any = true;
        }
    }
    if (any || !field.empty() || !rows.back().empty()) endField();
    rows.erase(std::remove_if(rows.begin(), rows.end(),
                              [](const std::vector<std::string>& r) { return std::all_of(r.begin(), r.end(), [](const std::string& f) { return f.empty(); }); }),
               rows.end());
    return rows;
}

const char* const kSheetColumns[] = {"Context", "Source", "Form", "Translation", "Status", "Correction", "Approved", "Note"};

}  // namespace

std::string interfaceReviewSheet(const std::string& ts, bool all) {
    std::vector<Message> msgs;
    std::string out = "\xEF\xBB\xBF";
    for (const char* c : kSheetColumns) out += (out.size() > 3 ? "," : "") + csvField(c);
    out += "\r\n";
    if (!parse(ts, msgs, nullptr)) return out;
    for (const Message& m : msgs) {
        if (m.vanished || (!all && !m.unfinished)) continue;
        const std::vector<std::string> texts = m.numerus ? m.forms : std::vector<std::string>{unescape(m.translation)};
        const std::string status = !m.unfinished ? "finished" : hasText(m) ? "draft" : "untranslated";
        for (size_t f = 0; f < std::max<size_t>(1, texts.size()); ++f) {
            const std::string text = f < texts.size() ? texts[f] : std::string();
            out += csvField(m.context) + ',' + csvField(m.source) + ',' + csvField(m.numerus ? std::to_string(f + 1) : std::string()) + ',' +
                   csvField(text) + ',' + csvField(status) + ",\"\",\"\"," + csvField(f == 0 ? m.comment : std::string()) + "\r\n";
        }
    }
    return out;
}

bool applyInterfaceReview(const std::string& ts, const std::string& sheet, std::string& out, InterfaceReviewStats* stats, std::string* error) {
    std::vector<Message> msgs;
    if (!parse(ts, msgs, error)) return false;
    const auto rows = csvRows(sheet);
    if (rows.empty()) {
        if (error) *error = "the sheet is empty";
        return false;
    }
    // The columns by their names, in any order.
    std::map<std::string, size_t> column;
    for (size_t c = 0; c < rows[0].size(); ++c) column[QString::fromStdString(rows[0][c]).trimmed().toLower().toStdString()] = c;
    if (!column.count("context") || !column.count("source")) {
        if (error) *error = "the sheet has no Context and Source columns";
        return false;
    }
    auto cell = [&](const std::vector<std::string>& row, const char* name) {
        const auto it = column.find(name);
        return it != column.end() && it->second < row.size() ? row[it->second] : std::string();
    };
    std::map<std::pair<std::string, std::string>, size_t> byText;
    for (size_t i = 0; i < msgs.size(); ++i)
        if (!msgs[i].vanished) byText.emplace(std::make_pair(msgs[i].context, msgs[i].source), i);
    const QString language = QString::fromStdString(languageOf(ts));
    InterfaceReviewStats st;
    // What the sheet says of each text: each form's new translation (a correction, or the approved translation), and
    // whether a speaker approved or corrected it.
    struct Review {
        std::map<size_t, QString> forms;
        bool corrected = false, cleared = false, rejected = false;
        std::string note;  // (only a note written changes the comment: an empty cell leaves it as it is)
    };
    std::map<size_t, Review> reviews;
    auto reject = [&](const std::vector<std::string>& row, const std::string& why) {
        st.rejected.push_back(cell(row, "context") + " | " + cell(row, "source") + (cell(row, "form").empty() ? "" : " [" + cell(row, "form") + "]") +
                              ": " + why);
    };
    for (size_t r = 1; r < rows.size(); ++r) {
        const auto& row = rows[r];
        ++st.rows;
        const auto it = byText.find({cell(row, "context"), cell(row, "source")});
        if (it == byText.end()) {
            reject(row, "no longer in the file");
            continue;
        }
        const Message& m = msgs[it->second];
        Review& rv = reviews[it->second];
        const QString source = QString::fromStdString(m.source);
        const size_t form = m.numerus ? size_t(std::max(1, std::atoi(cell(row, "form").c_str()))) - 1 : 0;
        if (m.numerus && form >= std::max<size_t>(1, m.forms.size())) {
            reject(row, "the language has no such plural form");
            continue;
        }
        const QString approved = QString::fromStdString(cell(row, "approved")).trimmed().toLower();
        const bool yes = QStringList{"yes", "y", "x", "ok", "1", "true", "✓", "✔"}.contains(approved);
        const bool no = QStringList{"no", "n", "0", "false", "✗"}.contains(approved);
        if (const std::string note = QString::fromStdString(cell(row, "note")).trimmed().toStdString(); !note.empty() && rv.note.find(note) == std::string::npos)
            rv.note = rv.note.empty() ? note : rv.note + "\n" + note;
        const std::string correction = cell(row, "correction");
        QString text = QString::fromStdString(!QString::fromStdString(correction).trimmed().isEmpty() ? correction : yes ? cell(row, "translation") : std::string());
        if (text.trimmed().isEmpty()) {
            if (yes) reject(row, "nothing to approve: the text has no translation");
            else if (no && !rv.rejected) rv.cleared = true;
            continue;
        }
        // (a spreadsheet often loses the whitespace around a text, and a speaker the accelerator: both put back)
        text = text.trimmed();
        putAccelerator(source, text, language);
        text = leadingSpace(source) + text + trailingSpace(source);
        const QStringList wrong = problems(source, text) + wordProblems(source, text, language);
        if (!wrong.isEmpty()) {
            reject(row, wrong.join(' ').toStdString());
            rv.rejected = true;
            continue;
        }
        rv.forms[form] = text;
        rv.corrected = rv.corrected || !QString::fromStdString(correction).trimmed().isEmpty();
    }
    std::vector<std::tuple<size_t, size_t, std::string>> edits;  // (start, end, text), applied from the end
    for (auto& [i, rv] : reviews) {
        const Message& m = msgs[i];
        const size_t count = m.numerus ? std::max<size_t>(1, m.forms.size()) : 1;
        std::vector<QString> forms;
        for (size_t f = 0; f < count; ++f) {
            const std::string was = m.numerus ? (f < m.forms.size() ? m.forms[f] : std::string()) : unescape(m.translation);
            forms.push_back(rv.forms.count(f) ? rv.forms[f] : QString::fromStdString(was));
        }
        const bool all = rv.forms.size() == count && !rv.rejected;
        if (!rv.forms.empty()) {
            edits.emplace_back(m.elementStart, m.elementEnd, translationElement(m, forms, all, indentAt(ts, m.elementStart)));
            if (all) ++st.finished;
            if (rv.corrected) ++st.corrected;
        } else if (rv.cleared && m.unfinished && hasText(m)) {
            for (QString& f : forms) f.clear();
            edits.emplace_back(m.elementStart, m.elementEnd, translationElement(m, forms, false, indentAt(ts, m.elementStart)));
            ++st.cleared;
        }
        if (!rv.note.empty() && rv.note != m.comment) {
            const std::string element = "<translatorcomment>" + escape(rv.note) + "</translatorcomment>";
            if (m.commentEnd) edits.emplace_back(m.commentStart, m.commentEnd, element);
            else edits.emplace_back(m.elementStart, m.elementStart, element + "\n" + indentAt(ts, m.elementStart));
            ++st.notes;
        }
    }
    // (from the end; where a comment goes in just before a translation that changes, the translation first)
    std::sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) {
        return std::get<0>(a) != std::get<0>(b) ? std::get<0>(a) > std::get<0>(b) : std::get<1>(a) > std::get<1>(b);
    });
    out = ts;
    for (const auto& [from, to, text] : edits) out.replace(from, to - from, text);
    if (stats) *stats = st;
    return true;
}

bool applyMainWords(const std::string& ts, const std::string& table, std::string& out, MainWordsStats* stats, std::string* error) {
    std::vector<Message> msgs;
    if (!parse(ts, msgs, error)) return false;
    const auto rows = csvRows(table);
    std::map<std::string, size_t> column;
    if (!rows.empty())
        for (size_t c = 0; c < rows[0].size(); ++c) column[QString::fromStdString(rows[0][c]).trimmed().toStdString()] = c;
    if (!column.count("Context") || !column.count("English")) {
        if (error) *error = "the table has no Context and English columns";
        return false;
    }
    MainWordsStats st;
    st.rows = int(rows.size()) - 1;
    out = ts;
    const std::string code = languageOf(ts);
    const QString language = QString::fromStdString(code);
    st.language = column.count(code) > 0;
    if (!st.language) {
        if (stats) *stats = st;
        return true;
    }
    auto cell = [&](const std::vector<std::string>& row, const std::string& name) {
        const size_t c = column.at(name);
        return c < row.size() ? row[c] : std::string();
    };
    std::map<std::pair<std::string, std::string>, size_t> byText;  // (context, English) -> row
    std::vector<int> uses(rows.size(), 0);
    auto problem = [&](size_t r, const std::string& why) {
        const std::string context = cell(rows[r], "Context");
        st.problems.push_back((context.empty() ? std::string() : context + " | ") + cell(rows[r], "English") + ": " + why);
    };
    for (size_t r = 1; r < rows.size(); ++r)
        if (!byText.emplace(std::make_pair(cell(rows[r], "Context"), cell(rows[r], "English")), r).second) {
            problem(r, "the table has this row twice");
            uses[r] = -1;
        }
    std::vector<std::pair<size_t, std::string>> edits;  // (message, its new element)
    std::set<size_t> unusable;
    for (size_t i = 0; i < msgs.size(); ++i) {
        const Message& m = msgs[i];
        if (m.vanished) continue;
        auto it = byText.find({m.context, m.source});
        if (it == byText.end()) it = byText.find({std::string(), m.source});
        if (it == byText.end()) continue;
        const size_t r = it->second;
        ++uses[r];
        const QString source = QString::fromStdString(m.source);
        QString text = QString::fromStdString(cell(rows[r], code)).trimmed();
        if (text.isEmpty() || unusable.count(r)) continue;
        putAccelerator(source, text, language);
        text = leadingSpace(source) + text + trailingSpace(source);
        QStringList wrong = problems(source, text) + wordProblems(source, text, QString::fromStdString(code));
        if (m.numerus) wrong = {QStringLiteral("A plural has more than one form: the table holds none.")};
        else if (wrong.isEmpty() && garbledDraft(m.source, text.toStdString())) wrong = {QStringLiteral("The translation is garbled.")};
        if (!wrong.isEmpty()) {
            problem(r, wrong.join(' ').toStdString());
            unusable.insert(r);
            continue;
        }
        ++st.texts;
        if (unescape(m.translation) == text.toStdString()) continue;
        if (!m.unfinished) {
            st.checked.push_back(m.context + " | " + m.source + ": " + unescape(m.translation) + " (the table: " + text.toStdString() + ")");
            continue;
        }
        edits.push_back({i, translationElement(m, {text}, false, indentAt(ts, m.elementStart))});
        ++st.written;
    }
    for (size_t r = 1; r < rows.size(); ++r)
        if (uses[r] == 0) problem(r, "no such text in the interface");
    for (auto it = edits.rbegin(); it != edits.rend(); ++it) {
        const Message& m = msgs[it->first];
        out.replace(m.elementStart, m.elementEnd - m.elementStart, it->second);
    }
    if (stats) *stats = st;
    return true;
}

std::vector<std::string> engineInterfaceTexts() {
    std::set<std::string> texts;
    auto add = [&](const std::string& t) {
        if (std::any_of(t.begin(), t.end(), [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); })) texts.insert(t);
    };
    auto addEffect = [&](const EffectInfo& e) {
        add(e.displayName);
        add(e.group);
        for (const ParamInfo& p : e.params) {
            add(p.label);
            for (const std::string& c : p.choices) add(c);
        }
        for (const StringParamInfo& sp : e.strings) {
            add(sp.label);
            // (A choice of words; a Track setting's first is its "none". Fonts and files are names, not words.)
            if (sp.kind == StringKind::Choice) for (const std::string& c : sp.choices) add(c);
            if (sp.kind == StringKind::Track && !sp.choices.empty()) add(sp.choices.front());
        }
    };
    for (const EffectInfo& e : effectCatalog()) addEffect(e);
    addEffect(maskInfo());  // (every effect's mask)
    // (a Parametric EQ's band types and slopes, shown in its bands' settings; and the settings' names, the numbered
    // bands' as patterns, "Band %1 (Hz)", which app/Language.h engine() fills in)
    for (const std::string& t : eqBandTypes()) add(t);
    for (const std::string& t : eqSlopes()) add(t);
    for (const std::string& t : eqDynamicsModes()) add(t);
    for (const ParamInfo& p : convolutionReverbRightParams()) add(p.label);  // (a room whose right side is its own)
    for (const char* band : {"low", "high", "b%1"})
        for (const ParamInfo& p : eqBandParams(band, -1, 1)) add(p.label);
    for (const ShapeItemKind& k : shapeItemKinds()) {
        add(k.label);
        for (const ParamInfo& p : k.params) {
            add(p.label);
            for (const std::string& c : p.choices) add(c);
        }
    }
    for (const std::string& m : blendModes()) add(blendModeLabel(m));
    for (const TitleTemplate& t : titleTemplates()) add(t.name);
    for (const HdrZone& z : hdrZones()) add(z.label);
    for (const HueVector& v : colorSliceVectors()) add(v.label);
    for (const ColorSpace& cs : colorSpaces()) add(cs.label);
    for (const ExportPreset& p : exportPresetsOfEveryBuild()) add(p.name), add(p.description);
    for (const std::string& c : exrCompressions()) add(exrCompressionLabel(c));
    for (int k = kAdrToRecord; k <= kAdrOmitted; ++k) add(adrStatusName(k));
    // Names that projects, scripts and the agent link keep in English and the interface shows in its own language.
    add("Default");  // (a clip with no label of its own)
    for (int i = 0; i < labelCount(); ++i) add(labelName(i));
    add(kDefaultAlbum);
    for (int k = 0; k < kAutomationModes; ++k) add(automationModeName(AutomationMode(k)));
    for (MergeSide s : {MergeSide::Mine, MergeSide::Theirs, MergeSide::Both}) add(mergeSideName(s));
    for (auto k : {MergeChange::Added, MergeChange::Removed, MergeChange::Changed}) add(mergeChangeKindName(k));
    for (const std::string& l : dmeLanguages()) add(dmeLanguageName(l));
    // (the names of nodes not named: "Mask %1")
    auto addNode = [&](std::string name) { add(name.replace(name.find('0'), 1, "%1")); };
    for (const std::string& kind : compositeNodeKinds()) {
        CompositeNode n;
        n.kind = kind, n.key = 0;
        addNode(compositeNodeName(n));
    }
    for (const char* kind : {"corrector", "parallel", "layer", "key_mixer", "splitter", "combiner", "compound", "matte"}) {
        GradeNode n;
        n.kind = kind, n.key = 0;
        addNode(gradeNodeName(n));
    }
    for (const edit::SpeedRampPreset& r : edit::speedRampPresets()) add(r.name), add(r.description);
    for (PaperworkList l : {PaperworkList::CueSheet, PaperworkList::DialogueList, PaperworkList::AsBroadcast, PaperworkList::Ccsl}) add(paperworkListName(l));
    for (const MediaField& f : mediaFields()) {
        add(f.label);
        for (const RuleOp& o : ruleOps(f.type)) add(o.label);
    }
    for (AnimationSlot slot : {AnimationSlot::In, AnimationSlot::Out, AnimationSlot::Combo})
        for (const AnimationPreset& a : animationPresets(slot)) add(a.name);
    for (AudioRole r : {AudioRole::Dialogue, AudioRole::Music, AudioRole::Effects, AudioRole::Silence}) add(audioRoleName(r));
    for (const CaptionLook& l : captionLooks()) add(l.name);
    for (const std::string& t : captionPlaceNames()) add(t);
    for (const std::string& t : captionIssueTexts()) add(t);
    for (const FilmGauge& g : filmGauges()) add(g.name);
    for (ChangeKind k : {ChangeKind::Added, ChangeKind::Removed, ChangeKind::Trimmed, ChangeKind::Moved, ChangeKind::Changed}) add(changeKindName(k));
    for (CutEventKind k : {CutEventKind::Same, CutEventKind::Moved, CutEventKind::Inserted, CutEventKind::Extended, CutEventKind::Deleted, CutEventKind::Trimmed})
        add(cutEventName(k));
    for (ConformVerdict v : {ConformVerdict::Matches, ConformVerdict::Reframed, ConformVerdict::Slipped, ConformVerdict::OtherTake, ConformVerdict::Missing, ConformVerdict::NoMatch})
        add(conformVerdictName(v));
    for (const std::string& n : intelligibilityPresetNames()) add(n);
    for (const TranslationLanguage& l : translationLanguages()) add(l.name);
    for (const CloneLanguage& l : voiceCloneLanguages()) add(l.name);
    return {texts.begin(), texts.end()};
}

std::string engineInterfaceTextsSource(const std::vector<std::string>& texts) {
    std::string out =
        "// Written by `montage-cli interface-texts -o src/app/EngineTexts.cpp` (media/InterfaceDrafts.h): the texts the\n"
        "// engine gives the interface to show, for lupdate to find under the name \"Engine\". Not to be edited by hand.\n"
        "#include \"Language.h\"\n"
        "\n"
        "#include <QtGlobal>\n"
        "#include <iterator>\n"
        "\n"
        "namespace montage::language {\n"
        "\n"
        "namespace {\n"
        "\n"
        "const char* const kTexts[] = {\n";
    for (const std::string& t : texts) {
        out += "    QT_TRANSLATE_NOOP(\"Engine\", \"";
        for (char c : t) {
            if (c == '"' || c == '\\') out += '\\', out += c;
            else if (c == '\n') out += "\\n";
            else if (c == '\t') out += "\\t";
            else out += c;
        }
        out += "\"),\n";
    }
    out +=
        "};\n"
        "\n"
        "}  // namespace\n"
        "\n"
        "std::vector<std::string> listedEngineTexts() { return {std::begin(kTexts), std::end(kTexts)}; }\n"
        "\n"
        "}  // namespace montage::language\n";
    return out;
}

}  // namespace montage
