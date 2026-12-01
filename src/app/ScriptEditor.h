// Montage — the Script Console's editor (app/ScriptConsole.h): Lua or Python highlighted as it is typed (keywords,
// strings, comments, numbers, the language's own functions and the names after "montage."), and completion
// (Ctrl+Space, and by itself after "montage." or three letters of a word): Montage's tools by their short names after
// "montage.", else the language's keywords and functions and the words already in the script.
#pragma once

#include <QPlainTextEdit>
#include <QStringList>
#include <QSyntaxHighlighter>
#include <functional>

class QCompleter;
class QStringListModel;

namespace montage {

class ScriptHighlighter : public QSyntaxHighlighter {
    Q_OBJECT
public:
    // What a stretch of text is, kept on its format (QTextFormat::UserProperty) so that it can be asked.
    enum Kind { Plain = 0, Keyword, Builtin, String, Comment, Number, Tool };
    static constexpr int kKindProperty = QTextFormat::UserProperty + 1;

    explicit ScriptHighlighter(QTextDocument* doc);
    void setPython(bool on);
    bool python() const { return python_; }
    // The kind of the text at `position` of `block` as highlighted (Plain where nothing is marked).
    static Kind kindAt(const QTextBlock& block, int position);

protected:
    void highlightBlock(const QString& text) override;

private:
    void mark(int from, int length, Kind kind);
    bool python_ = false;
};

class ScriptEditor : public QPlainTextEdit {
    Q_OBJECT
public:
    explicit ScriptEditor(QWidget* parent = nullptr);
    void setPython(bool on);
    bool python() const;
    // Where the tools' names come from (asked when first needed, until it answers some).
    void setToolSource(std::function<QStringList()> source) { toolSource_ = std::move(source); }
    ScriptHighlighter* highlighter() const { return highlighter_; }
    QCompleter* completer() const { return completer_; }
    // What completion offers at `position`: the candidates for the word being typed there (`prefix`), in order.
    QStringList completionsAt(int position, QString* prefix = nullptr) const;
    // Shows the completions at the cursor (when there are any); true when shown.
    bool complete();
    // The rest of `word` put in at the cursor, in place of the part already typed.
    void insertCompletion(const QString& word);
    // The language's keywords and its own functions (for completion and highlighting).
    static const QStringList& keywords(bool python);
    static const QStringList& builtins(bool python);
    // The montage module's own names (not tools): call, tools, json and the rest.
    static const QStringList& montageNames(bool python);

protected:
    void keyPressEvent(QKeyEvent* e) override;
    void focusInEvent(QFocusEvent* e) override;

private:
    const QStringList& tools() const;
    ScriptHighlighter* highlighter_;
    QCompleter* completer_;
    QStringListModel* model_;
    std::function<QStringList()> toolSource_;
    mutable QStringList tools_;  // short names
    mutable bool toolsAsked_ = false;
};

}  // namespace montage
