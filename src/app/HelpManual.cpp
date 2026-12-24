#include "HelpManual.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSplitter>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

namespace montage {

namespace {

ManualPage readPage(const QString& path, const QString& name) {
    ManualPage p;
    p.name = name;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return p;
    // (line ends as in the repository, whatever a Windows checkout made of them)
    const QStringList lines = QString::fromUtf8(f.readAll()).replace(QLatin1String("\r\n"), QLatin1String("\n")).split(QLatin1Char('\n'));
    static const QRegularExpression marker(QStringLiteral("^<!--\\s*panels:\\s*(.*?)\\s*-->\\s*$"));
    static const QRegularExpression heading(QStringLiteral("^#{1,6}\\s+(.*?)\\s*$"));
    QStringList waiting, out;
    for (const QString& line : lines) {
        if (const auto m = marker.match(line); m.hasMatch()) {
            waiting += m.captured(1).split(QLatin1Char(' '), Qt::SkipEmptyParts);
            continue;
        }
        if (const auto h = heading.match(line); h.hasMatch()) {
            if (p.title.isEmpty()) p.title = h.captured(1);
            for (const QString& panel : waiting) p.panels.insert(panel, h.captured(1));
            waiting.clear();
        }
        out << line;
    }
    p.markdown = out.join(QLatin1Char('\n'));
    if (p.title.isEmpty()) p.title = name;
    return p;
}

}  // namespace

const std::vector<ManualPage>& manualPages() {
    static const std::vector<ManualPage> pages = [] {
        std::vector<ManualPage> v;
        const QDir manual(QStringLiteral(":/montage/manual"));
        for (const QString& file : manual.entryList({QStringLiteral("*.md")}, QDir::Files, QDir::Name))
            v.push_back(readPage(manual.filePath(file), file.chopped(3)));
        for (const char* name : {"release-notes", "known-issues"})
            v.push_back(readPage(QStringLiteral(":/montage/docs/%1.md").arg(QLatin1String(name)), QLatin1String(name)));
        return v;
    }();
    return pages;
}

bool manualSectionFor(const QString& panel, QString* page, QString* heading) {
    for (const ManualPage& p : manualPages()) {
        const auto it = p.panels.constFind(panel);
        if (it == p.panels.constEnd()) continue;
        if (page) *page = p.name;
        if (heading) *heading = it.value();
        return true;
    }
    return false;
}

QString panelOf(const QWidget* w) {
    for (; w; w = w->parentWidget()) {
        if (const auto* dock = qobject_cast<const QDockWidget*>(w)) {
            // (a script's own panel: the Script Console's section)
            if (dock->objectName().startsWith(QLatin1String("scriptPanel_"))) return QStringLiteral("scripts");
            return dock->objectName();
        }
        if (const auto* window = qobject_cast<const QMainWindow*>(w->parentWidget()); window && window->centralWidget() == w)
            return QStringLiteral("timeline");
    }
    return {};
}

HelpManual::HelpManual(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("helpManual"));
    setWindowTitle(tr("Montage Manual"));
    resize(900, 720);
    auto* lay = new QVBoxLayout(this);
    auto* top = new QHBoxLayout;
    search_ = new QLineEdit(this);
    search_->setObjectName(QStringLiteral("manualSearch"));
    search_->setPlaceholderText(tr("Search the manual"));
    search_->setClearButtonEnabled(true);
    search_->setAccessibleName(tr("Search the manual"));
    top->addWidget(search_, 1);
    found_ = new QLabel(this);
    found_->setObjectName(QStringLiteral("manualFound"));
    top->addWidget(found_);
    lay->addLayout(top);
    auto* split = new QSplitter(this);
    pages_ = new QListWidget(split);
    pages_->setObjectName(QStringLiteral("manualPages"));
    pages_->setAccessibleName(tr("Pages"));
    for (const ManualPage& p : manualPages()) {
        auto* item = new QListWidgetItem(p.title, pages_);
        item->setData(Qt::UserRole, p.name);
    }
    view_ = new QTextBrowser(split);
    view_->setObjectName(QStringLiteral("manualPage"));
    view_->setAccessibleName(tr("Manual page"));
    view_->setOpenLinks(false);
    split->addWidget(pages_);
    split->addWidget(view_);
    split->setStretchFactor(1, 1);
    split->setSizes({220, 680});
    lay->addWidget(split, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(pages_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        if (item && item->data(Qt::UserRole).toString() != shown_) showPage(item->data(Qt::UserRole).toString());
    });
    connect(search_, &QLineEdit::textChanged, this, [this](const QString& words) { search(words); });
    connect(search_, &QLineEdit::returnPressed, this, [this] { findNext(); });
    connect(view_, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
        if (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http")) QDesktopServices::openUrl(url);
        else if (url.path().endsWith(QLatin1String(".md"))) showPage(QFileInfo(url.path()).completeBaseName(), QString());
    });
    if (!manualPages().empty()) showPage(manualPages().front().name);
}

HelpManual* HelpManual::open(QWidget* parent) {
    QWidget* window = parent ? parent->window() : nullptr;
    auto* m = window ? window->findChild<HelpManual*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
    if (!m) m = new HelpManual(window);
    m->show();
    m->raise();
    m->activateWindow();
    return m;
}

HelpManual* HelpManual::openFor(QWidget* parent, const QWidget* inside) {
    HelpManual* m = open(parent);
    if (!m->showPanel(panelOf(inside)) && !manualPages().empty()) m->showPage(manualPages().front().name);
    return m;
}

bool HelpManual::showPage(const QString& name, const QString& heading) {
    const ManualPage* page = nullptr;
    for (const ManualPage& p : manualPages())
        if (p.name == name) page = &p;
    if (!page) return false;
    if (shown_ != name) {
        shown_ = name;
        view_->setMarkdown(page->markdown);
        for (int i = 0; i < pages_->count(); ++i)
            if (pages_->item(i)->data(Qt::UserRole).toString() == name) {
                pages_->item(i)->setHidden(false);
                pages_->setCurrentRow(i);
            }
        mark();
    }
    if (heading.isEmpty()) {
        view_->moveCursor(QTextCursor::Start);
        view_->verticalScrollBar()->setValue(0);
        return true;
    }
    return goToHeading(heading);
}

bool HelpManual::showPanel(const QString& panel) {
    QString page, heading;
    return !panel.isEmpty() && manualSectionFor(panel, &page, &heading) && showPage(page, heading);
}

bool HelpManual::goToHeading(const QString& heading) {
    for (QTextBlock b = view_->document()->begin(); b.isValid(); b = b.next()) {
        if (b.blockFormat().headingLevel() == 0 || b.text().trimmed() != heading) continue;
        // (at the top of the view: to the end first, then back to the heading)
        view_->verticalScrollBar()->setValue(view_->verticalScrollBar()->maximum());
        view_->setTextCursor(QTextCursor(b));
        view_->ensureCursorVisible();
        return true;
    }
    return false;
}

QString HelpManual::currentPage() const { return shown_; }

QString HelpManual::currentHeading() const {
    for (QTextBlock b = view_->textCursor().block(); b.isValid(); b = b.previous())
        if (b.blockFormat().headingLevel() > 0) return b.text().trimmed();
    return {};
}

int HelpManual::search(const QString& words) {
    words_ = words.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    int found = 0, first = -1;
    bool shownFound = false;
    for (int i = 0; i < pages_->count() && i < int(manualPages().size()); ++i) {
        const QString text = manualPages()[size_t(i)].markdown.toLower();
        bool all = true;
        for (const QString& w : words_) all = all && text.contains(w);
        pages_->item(i)->setHidden(!all);
        if (!all) continue;
        ++found;
        if (first < 0) first = i;
        shownFound |= manualPages()[size_t(i)].name == shown_;
    }
    found_->setText(words_.isEmpty() ? QString() : found == 0 ? tr("Nothing found") : tr("%n page(s)", nullptr, found));
    if (!shownFound && first >= 0) showPage(manualPages()[size_t(first)].name);
    else mark();
    if (!words_.isEmpty() && marked_ > 0) {
        view_->moveCursor(QTextCursor::Start);
        findNext();
    }
    return found;
}

void HelpManual::mark() {
    QList<QTextEdit::ExtraSelection> marks;
    QTextCharFormat look;
    look.setBackground(palette().highlight());
    look.setForeground(palette().highlightedText());
    for (const QString& w : words_) {
        for (QTextCursor c = view_->document()->find(w); !c.isNull(); c = view_->document()->find(w, c)) {
            QTextEdit::ExtraSelection s;
            s.cursor = c;
            s.format = look;
            marks << s;
        }
    }
    marked_ = int(marks.size());
    view_->setExtraSelections(marks);
}

int HelpManual::marked() const { return marked_; }

bool HelpManual::findNext() {
    if (words_.isEmpty()) return false;
    // (the first word's next place on this page; else the next page found that has it)
    const QTextCursor next = view_->document()->find(words_.front(), view_->textCursor());
    if (!next.isNull()) {
        view_->setTextCursor(next);
        view_->ensureCursorVisible();
        return true;
    }
    int at = -1;
    for (int i = 0; i < int(manualPages().size()); ++i)
        if (manualPages()[size_t(i)].name == shown_) at = i;
    for (int step = 1; step <= pages_->count(); ++step) {
        const int i = (at + step) % pages_->count();
        if (pages_->item(i)->isHidden() || i == at) continue;
        showPage(manualPages()[size_t(i)].name);
        view_->moveCursor(QTextCursor::Start);
        const QTextCursor c = view_->document()->find(words_.front());
        if (c.isNull()) continue;
        view_->setTextCursor(c);
        view_->ensureCursorVisible();
        return true;
    }
    return false;
}

}  // namespace montage
