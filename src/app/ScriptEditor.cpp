#include "ScriptEditor.h"

#include <QAbstractItemView>
#include <QCompleter>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSet>
#include <QStringListModel>
#include <QTextBlock>
#include <QTextLayout>
#include <algorithm>

namespace montage {

namespace {

bool wordChar(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); }

// Block states that carry a construct over lines: Lua's long strings and comments (with their level of "="), and
// Python's triple-quoted strings.
constexpr int kLuaString = 1000, kLuaComment = 2000, kPySingle = 3001, kPyDouble = 3002;

// At `i` a Lua long bracket ("[", any number of "=", "["): its level, else -1.
int longBracket(const QString& t, int i) {
    if (i >= t.size() || t[i] != QLatin1Char('[')) return -1;
    int j = i + 1;
    while (j < t.size() && t[j] == QLatin1Char('=')) ++j;
    return j < t.size() && t[j] == QLatin1Char('[') ? j - i - 1 : -1;
}

QString longClose(int level) { return QLatin1Char(']') + QString(level, QLatin1Char('=')) + QLatin1Char(']'); }

// Where a quoted string that opened before `from` ends (just after its closing `quote`, which may be three long), or -1
// when it runs past the line; a backslash escapes the character after it.
int stringEnd(const QString& t, int from, const QString& quote) {
    for (int i = from; i < t.size(); ++i) {
        if (t[i] == QLatin1Char('\\')) {
            ++i;
            continue;
        }
        if (t.mid(i, quote.size()) == quote) return i + int(quote.size());
    }
    return -1;
}

QTextCharFormat formatOf(ScriptHighlighter::Kind kind) {
    QTextCharFormat f;
    f.setProperty(ScriptHighlighter::kKindProperty, int(kind));
    // (colours that read on the dark and the light theme alike)
    switch (kind) {
        case ScriptHighlighter::Keyword:
            f.setForeground(QColor(0x4a, 0x8c, 0xe0));
            f.setFontWeight(QFont::Bold);
            break;
        case ScriptHighlighter::Builtin: f.setForeground(QColor(0x3a, 0xa0, 0xb8)); break;
        case ScriptHighlighter::String: f.setForeground(QColor(0xc8, 0x78, 0x30)); break;
        case ScriptHighlighter::Comment:
            f.setForeground(QColor(0x88, 0x88, 0x88));
            f.setFontItalic(true);
            break;
        case ScriptHighlighter::Number: f.setForeground(QColor(0x3c, 0xa8, 0x6c)); break;
        case ScriptHighlighter::Tool: f.setForeground(QColor(0xa8, 0x6c, 0xd0)); break;
        case ScriptHighlighter::Plain: break;
    }
    return f;
}

}  // namespace

ScriptHighlighter::ScriptHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}

void ScriptHighlighter::setPython(bool on) {
    if (on == python_) return;
    python_ = on;
    rehighlight();
}

ScriptHighlighter::Kind ScriptHighlighter::kindAt(const QTextBlock& block, int position) {
    if (!block.layout()) return Plain;
    for (const QTextLayout::FormatRange& r : block.layout()->formats())
        if (position >= r.start && position < r.start + r.length) return Kind(r.format.property(kKindProperty).toInt());
    return Plain;
}

void ScriptHighlighter::mark(int from, int length, Kind kind) {
    if (length > 0) setFormat(from, length, formatOf(kind));
}

void ScriptHighlighter::highlightBlock(const QString& text) {
    const int n = int(text.size());
    int i = 0;
    const int state = std::max(0, previousBlockState());
    setCurrentBlockState(0);
    // A construct carried on from the line before.
    if (!python_ && state >= kLuaString && state < kLuaComment + 1000) {
        const bool comment = state >= kLuaComment;
        const QString close = longClose(state - (comment ? kLuaComment : kLuaString));
        const int end = int(text.indexOf(close));
        if (end < 0) {
            mark(0, n, comment ? Comment : String);
            setCurrentBlockState(state);
            return;
        }
        i = end + int(close.size());
        mark(0, i, comment ? Comment : String);
    } else if (python_ && (state == kPySingle || state == kPyDouble)) {
        const int end = stringEnd(text, 0, state == kPySingle ? QStringLiteral("'''") : QStringLiteral("\"\"\""));
        if (end < 0) {
            mark(0, n, String);
            setCurrentBlockState(state);
            return;
        }
        mark(0, end, String);
        i = end;
    }
    const QStringList& keywords = ScriptEditor::keywords(python_);
    const QStringList& builtins = ScriptEditor::builtins(python_);
    while (i < n) {
        const QChar c = text[i];
        // Comments.
        if (!python_ && text.mid(i, 2) == QLatin1String("--")) {
            const int level = longBracket(text, i + 2);
            if (level >= 0) {
                const QString close = longClose(level);
                const int end = int(text.indexOf(close, i + 4 + level));
                if (end < 0) {
                    mark(i, n - i, Comment);
                    setCurrentBlockState(kLuaComment + level);
                    return;
                }
                mark(i, end + int(close.size()) - i, Comment);
                i = end + int(close.size());
                continue;
            }
            mark(i, n - i, Comment);
            return;
        }
        if (python_ && c == QLatin1Char('#')) {
            mark(i, n - i, Comment);
            return;
        }
        // Strings: Lua's long ones, Python's with a prefix (r, b, f, u) or triple quotes, and quoted ones.
        if (!python_) {
            if (const int level = longBracket(text, i); level >= 0) {
                const QString close = longClose(level);
                const int end = int(text.indexOf(close, i + 2 + level));
                if (end < 0) {
                    mark(i, n - i, String);
                    setCurrentBlockState(kLuaString + level);
                    return;
                }
                mark(i, end + int(close.size()) - i, String);
                i = end + int(close.size());
                continue;
            }
        }
        int quoteAt = -1;
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            quoteAt = i;
        } else if (python_ && QStringLiteral("rRbBfFuU").contains(c) && (i == 0 || !wordChar(text[i - 1]))) {
            int j = i + 1;
            if (j < n && QStringLiteral("rRbBfF").contains(text[j]) && text[j].toLower() != c.toLower()) ++j;
            if (j < n && (text[j] == QLatin1Char('"') || text[j] == QLatin1Char('\''))) quoteAt = j;
        }
        if (quoteAt >= 0) {
            const QChar q = text[quoteAt];
            if (python_ && text.mid(quoteAt, 3) == QString(3, q)) {
                const int end = stringEnd(text, quoteAt + 3, QString(3, q));
                if (end < 0) {
                    mark(i, n - i, String);
                    setCurrentBlockState(q == QLatin1Char('\'') ? kPySingle : kPyDouble);
                    return;
                }
                mark(i, end - i, String);
                i = end;
                continue;
            }
            const int end = stringEnd(text, quoteAt + 1, QString(q));
            const int stop = end < 0 ? n : end;  // (one left open ends with its line)
            mark(i, stop - i, String);
            i = stop;
            continue;
        }
        // Numbers.
        if (c.isDigit() || (c == QLatin1Char('.') && i + 1 < n && text[i + 1].isDigit())) {
            if (i > 0 && wordChar(text[i - 1])) {
                ++i;
                continue;
            }
            int j = i + 1;
            while (j < n) {
                const QChar d = text[j];
                if (wordChar(d) || d == QLatin1Char('.')) ++j;
                else if ((d == QLatin1Char('+') || d == QLatin1Char('-')) && QStringLiteral("eEpP").contains(text[j - 1]) &&
                         !text.mid(i, 2).startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
                    ++j;
                else if ((d == QLatin1Char('+') || d == QLatin1Char('-')) && QStringLiteral("pP").contains(text[j - 1]))
                    ++j;
                else
                    break;
            }
            mark(i, j - i, Number);
            i = j;
            continue;
        }
        // Words: keywords, the language's own functions, and what follows "montage." (its tools and functions).
        if (c.isLetter() || c == QLatin1Char('_')) {
            int j = i + 1;
            while (j < n && wordChar(text[j])) ++j;
            const QString word = text.mid(i, j - i);
            int k = i - 1;
            while (k >= 0 && text[k].isSpace()) --k;
            const bool member = k >= 7 && (text[k] == QLatin1Char('.') || (!python_ && text[k] == QLatin1Char(':')));
            int m = k - 1;
            while (member && m >= 0 && text[m].isSpace()) --m;
            const bool ofMontage = member && m >= 6 && text.mid(m - 6, 7) == QLatin1String("montage") && (m - 7 < 0 || !wordChar(text[m - 7]));
            if (ofMontage) mark(i, j - i, Tool);
            else if (!member && keywords.contains(word)) mark(i, j - i, Keyword);
            else if (!member && builtins.contains(word)) mark(i, j - i, Builtin);
            i = j;
            continue;
        }
        ++i;
    }
}

// ---- The editor ----------------------------------------------------------------

ScriptEditor::ScriptEditor(QWidget* parent) : QPlainTextEdit(parent) {
    highlighter_ = new ScriptHighlighter(document());
    model_ = new QStringListModel(this);
    completer_ = new QCompleter(model_, this);
    completer_->setObjectName(QStringLiteral("scriptCompleter"));
    completer_->setWidget(this);
    completer_->setCompletionMode(QCompleter::UnfilteredPopupCompletion);  // (the list is made for the word typed)
    completer_->setCaseSensitivity(Qt::CaseSensitive);
    connect(completer_, qOverload<const QString&>(&QCompleter::activated), this, &ScriptEditor::insertCompletion);
}

void ScriptEditor::setPython(bool on) { highlighter_->setPython(on); }
bool ScriptEditor::python() const { return highlighter_->python(); }

const QStringList& ScriptEditor::keywords(bool python) {
    static const QStringList lua{"and",   "break", "do",  "else", "elseif", "end",    "false", "for",  "function", "goto", "if",
                                 "in",    "local", "nil", "not",  "or",     "repeat", "return", "then", "true",     "until", "while"};
    static const QStringList py{"False", "None",  "True",     "and",    "as",       "assert", "async",  "await", "break",
                                "class", "continue", "def",   "del",    "elif",     "else",   "except", "finally", "for",
                                "from",  "global", "if",      "import", "in",       "is",     "lambda", "nonlocal", "not",
                                "or",    "pass",  "raise",    "return", "try",      "while",  "with",   "yield"};
    return python ? py : lua;
}

const QStringList& ScriptEditor::builtins(bool python) {
    static const QStringList lua{"assert", "collectgarbage", "coroutine", "dofile", "error",  "getmetatable", "io",       "ipairs",
                                 "load",   "loadfile",       "math",      "montage", "next",  "os",           "package",  "pairs",
                                 "pcall",  "print",          "rawequal",  "rawget", "rawlen", "rawset",       "require",  "select",
                                 "self",   "setmetatable",   "string",    "table",  "tonumber", "tostring",   "type",     "utf8", "xpcall"};
    static const QStringList py{"abs",   "all",     "any",       "bool",   "bytes",  "dict",   "enumerate", "Exception", "filter",
                                "float", "format",  "getattr",   "hasattr", "int",   "isinstance", "len",  "list",      "map",
                                "max",   "min",     "montage",   "open",   "print",  "range",  "repr",      "reversed",  "round",
                                "self",  "set",     "setattr",   "sorted", "str",    "sum",    "super",     "tuple",     "type", "zip"};
    return python ? py : lua;
}

const QStringList& ScriptEditor::montageNames(bool python) {
    static const QStringList lua{"args", "call", "call_async", "jobs", "json", "now", "null", "panel", "poll", "project", "set_panel",
                                 "sleep", "tools", "wait_all"};
    static const QStringList py{"Job",   "ToolError", "args",    "call",      "call_async", "jobs",  "json", "now",
                                "null",  "panel",     "poll",    "project",   "set_panel",  "sleep", "tools", "wait_all"};
    return python ? py : lua;
}

const QStringList& ScriptEditor::tools() const {
    if (tools_.isEmpty() && toolSource_) {
        for (const QString& t : toolSource_()) tools_ << (t.startsWith(QLatin1String("montage_")) ? t.mid(8) : t);
        tools_.removeDuplicates();
    }
    return tools_;
}

QStringList ScriptEditor::completionsAt(int position, QString* prefixOut) const {
    const QTextBlock block = document()->findBlock(position);
    const QString line = block.text();
    const int at = std::clamp(position - block.position(), 0, int(line.size()));
    int start = at;
    while (start > 0 && wordChar(line[start - 1])) --start;
    const QString prefix = line.mid(start, at - start);
    if (prefixOut) *prefixOut = prefix;
    // In a comment or a string: nothing.
    if (start > 0) {
        const ScriptHighlighter::Kind k = ScriptHighlighter::kindAt(block, start - 1);
        if (k == ScriptHighlighter::Comment || k == ScriptHighlighter::String) return {};
    }
    // After "montage." (or Lua's "montage:"): its tools and functions.
    int k = start - 1;
    while (k >= 0 && line[k].isSpace()) --k;
    QStringList candidates;
    const bool member = k >= 0 && (line[k] == QLatin1Char('.') || (!python() && line[k] == QLatin1Char(':')));
    if (member) {
        int m = k - 1;
        while (m >= 0 && line[m].isSpace()) --m;
        if (m < 6 || line.mid(m - 6, 7) != QLatin1String("montage") || (m - 7 >= 0 && wordChar(line[m - 7]))) return {};
        candidates = tools() + montageNames(python());
    } else {
        if (prefix.isEmpty() || prefix[0].isDigit()) return {};
        candidates = keywords(python()) + builtins(python());
        // The words already in the script (but the one being typed).
        static const QRegularExpression word(QStringLiteral("[A-Za-z_][A-Za-z0-9_]{2,}"));
        const QString all = toPlainText();
        const int here = block.position() + start;
        for (auto it = word.globalMatch(all); it.hasNext();) {
            const QRegularExpressionMatch m = it.next();
            if (int(m.capturedStart()) != here) candidates << m.captured();
        }
    }
    QStringList out;
    QSet<QString> seen;
    for (const QString& c : candidates)
        if (c.startsWith(prefix) && c != prefix && !seen.contains(c)) {
            seen.insert(c);
            out << c;
        }
    std::sort(out.begin(), out.end(), [](const QString& a, const QString& b) {
        const int c = a.compare(b, Qt::CaseInsensitive);
        return c != 0 ? c < 0 : a < b;
    });
    return out;
}

bool ScriptEditor::complete() {
    const QStringList found = completionsAt(textCursor().position());
    if (found.isEmpty()) {
        completer_->popup()->hide();
        return false;
    }
    model_->setStringList(found);
    completer_->setCompletionPrefix(QString());
    QRect r = cursorRect();
    r.setWidth(completer_->popup()->sizeHintForColumn(0) + completer_->popup()->verticalScrollBar()->sizeHint().width() + 8);
    completer_->complete(r);
    completer_->popup()->setCurrentIndex(completer_->completionModel()->index(0, 0));  // (Return takes the first)
    return true;
}

void ScriptEditor::insertCompletion(const QString& word) {
    QString prefix;
    completionsAt(textCursor().position(), &prefix);
    if (!word.startsWith(prefix)) return;
    QTextCursor c = textCursor();
    c.insertText(word.mid(prefix.size()));
    setTextCursor(c);
}

void ScriptEditor::focusInEvent(QFocusEvent* e) {
    completer_->setWidget(this);
    QPlainTextEdit::focusInEvent(e);
}

void ScriptEditor::keyPressEvent(QKeyEvent* e) {
    if (completer_->popup()->isVisible()) {
        switch (e->key()) {
            case Qt::Key_Enter:
            case Qt::Key_Return:
            case Qt::Key_Escape:
            case Qt::Key_Tab:
            case Qt::Key_Backtab: e->ignore(); return;  // (the list takes them)
            default: break;
        }
    }
    if (e->key() == Qt::Key_Space && (e->modifiers() & Qt::ControlModifier)) {
        complete();
        return;
    }
    QPlainTextEdit::keyPressEvent(e);
    const QString typed = e->text();
    if (typed.isEmpty() || (e->modifiers() & (Qt::ControlModifier | Qt::AltModifier))) {
        if (e->key() != Qt::Key_Backspace) return;
    }
    QString prefix;
    const QStringList found = completionsAt(textCursor().position(), &prefix);
    const bool afterMember = (typed == QLatin1String(".") || typed == QLatin1String(":")) && !found.isEmpty();
    if (afterMember || (prefix.size() >= 3 && !found.isEmpty() && (completer_->popup()->isVisible() || wordChar(typed.isEmpty() ? QChar() : typed.back()))))
        complete();
    else if (completer_->popup()->isVisible() && (found.isEmpty() || prefix.isEmpty()) && !afterMember)
        completer_->popup()->hide();
}

}  // namespace montage
