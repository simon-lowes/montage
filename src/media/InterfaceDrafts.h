// Montage — first drafts of a translation of Montage's own interface (translations/montage_<language>.ts, Qt
// Linguist's format), from Opus-MT on this computer (media/Translator.h), for a translator to check and finish.
//
// Each text with no translation yet gets one, still marked unfinished so Qt Linguist lists it for review; finished
// translations are left as they are. A draft is kept only when it keeps every placeholder (%1, %L2, %n), and the
// keyboard mnemonic (&File) is put back on its first letter. Rich text is translated a run of words at a time, its tags
// kept as they are; a text without words ("%1 → %2") is its own draft; a plural ("%n clip(s)") gets the plural's draft in each of the language's forms, for the translator
// to put right.
//
// Then Qt Linguist's own checks of each translated text (accelerators, surrounding whitespace, ending punctuation,
// place markers), what of a draft can be put right mechanically, and a review sheet: a spreadsheet (CSV) a speaker of
// the language corrects, approves or comments on, applied back to the .ts file.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace montage {

struct InterfaceDraftStats {
    int messages = 0;   // in the file
    int finished = 0;   // translated and checked
    int drafted = 0;    // drafts added now
    int existing = 0;   // drafts there before
    int skipped = 0;    // left untranslated (a draft that lost a placeholder or came out garbled)
};

// Fills the untranslated texts of a .ts file's XML with drafts from `translate` (texts in, translations out, in order;
// false on failure). `limit` > 0 drafts at most that many.
bool draftInterfaceTranslation(const std::string& ts, const std::function<bool(const std::vector<std::string>&, std::vector<std::string>&)>& translate,
                               std::string& out, InterfaceDraftStats* stats = nullptr, int limit = 0, std::string* error = nullptr);

// How far a .ts file is translated.
InterfaceDraftStats interfaceTranslationStatus(const std::string& ts);

// One translated text that fails one of Qt Linguist's checks (its Validation menu): no accelerator where the source has
// one or one the source has not, other whitespace before or after the text, other punctuation at its end (a language's
// own full stop, question mark and colon count as the source's: "。", "؟", "："), or other place markers (%1, %L2). Or one
// that fails for its words: a name that reads the same in every language is not kept (Montage, HDR, IMF), or it says a word
// it never should, such as an insult a model wrote for "colourist".
struct InterfaceIssue {
    std::string context, source, translation;
    int form = -1;          // a plural's form, from 0; -1 for a text without plural forms
    bool finished = false;  // (a draft otherwise)
    std::string problem;    // in Qt Linguist's words, where it is one of its checks
};
std::vector<InterfaceIssue> checkInterfaceTranslation(const std::string& ts);

// Puts right what can be put right in the drafts (never a finished translation): the source's whitespace around the
// text, its ending punctuation in the language's own form, the accelerator on the first letter or a superfluous one
// taken off; a text without words ("°", "%1 (%2)") is the source's again when its draft changed the signs. A name a model translated is put back (IWF: IMF).
// A draft without the source's place markers, or that says what it never should, is taken out, so the text stays in English
// until translated.
struct InterfaceRepairStats {
    int repaired = 0;  // drafts put right
    int cleared = 0;   // drafts taken out
};
bool repairInterfaceDrafts(const std::string& ts, std::string& out, InterfaceRepairStats* stats = nullptr, std::string* error = nullptr);

// A review sheet for a speaker of the language (CSV, UTF-8; one row a text, or a plural's form): Context, Source,
// Form, Translation, Status (draft, untranslated or finished), Correction, Approved, Note. The texts still unfinished,
// or `all` of them.
std::string interfaceReviewSheet(const std::string& ts, bool all = false);

// Applies a filled-in review sheet to the .ts file: a text whose every form is approved ("yes", "x", "ok") or corrected
// is marked finished with that translation; one approved "no" loses its draft; a note becomes the text's translator
// comment, which Qt Linguist shows. A correction is kept only when it passes Qt Linguist's checks (the source's
// whitespace and an accelerator are put back first); one that fails, or a row whose text is no longer in the file, is
// listed in `rejected` and changes nothing.
struct InterfaceReviewStats {
    int rows = 0;       // rows read
    int finished = 0;   // texts marked finished
    int corrected = 0;  // texts given a reviewer's translation
    int cleared = 0;    // drafts taken out
    int notes = 0;      // translator comments written
    std::vector<std::string> rejected;
};
bool applyInterfaceReview(const std::string& ts, const std::string& sheet, std::string& out, InterfaceReviewStats* stats = nullptr,
                          std::string* error = nullptr);

// Puts the main words of the interface (translations/main-words.csv: menus, panels, tools, transport, common buttons
// and effects, chosen as film and television crews say them in each language) into a .ts file, so a draft from a model
// never stands where the table has the word. The table is a CSV with the columns Context, English, Place (where the
// text is seen, for the reader only) and one a language ("de", "zh_CN"). A row without a context is for that text
// wherever it stands, except where a row of its own names the context. The texts stay unfinished until a speaker checks
// them, and one a speaker has finished is left as it is. A cell left empty leaves the text to the drafts. The source's
// whitespace and accelerator are put back when a cell lacks them, as with a review sheet.
struct MainWordsStats {
    int rows = 0;                       // rows of words in the table
    int texts = 0;                      // texts of the file they are for
    int written = 0;                    // texts given the table's words now
    bool language = true;               // the table has a column for the file's language (else nothing is done)
    std::vector<std::string> checked;   // texts a speaker finished in other words than the table's
    std::vector<std::string> problems;  // rows that name no text of the file, or cannot be used, and why
};
bool applyMainWords(const std::string& ts, const std::string& table, std::string& out, MainWordsStats* stats = nullptr, std::string* error = nullptr);

// Whether a model's draft of `source` is garbled, so it is not kept: an "<unk>" for a word it had no piece for,
// backslashes or plus signs the source has not (written for words it could not place), or, in a language not written in
// Latin letters, an English word kept with its first letter lost ("Render Queue" as "+ ueue").
bool garbledDraft(const std::string& source, const std::string& draft);

// The texts the engine gives the interface to show: effects' names, groups, settings and choices, ready-made titles,
// colour spaces, export presets and their descriptions, OpenEXR compressions, ADR cue states. Sorted, each once. The
// interface translates them under the name "Engine" (app/Language.h engine()); app/EngineTexts.cpp lists them for
// lupdate, written by `montage-cli interface-texts`.
std::vector<std::string> engineInterfaceTexts();
// That listing's C++ source.
std::string engineInterfaceTextsSource(const std::vector<std::string>& texts);

}  // namespace montage
