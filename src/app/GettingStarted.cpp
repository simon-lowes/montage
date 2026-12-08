#include "GettingStarted.h"

#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFile>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QVBoxLayout>

namespace montage {

QString gettingStartedText() {
    QFile f(QStringLiteral(":/montage/docs/getting-started.md"));
    // Line ends as in the repository, whatever a Windows checkout made of them (CRLF).
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).replace(QLatin1String("\r\n"), QLatin1String("\n"))
                                       : QString();
}

QString headingAnchor(const QString& heading) {
    QString a = heading.trimmed().toLower();
    static const QRegularExpression drop(QStringLiteral("[^\\w\\- ]"), QRegularExpression::UseUnicodePropertiesOption);
    a.remove(drop);
    a.replace(QLatin1Char(' '), QLatin1Char('-'));
    return a;
}

GettingStartedDialog::GettingStartedDialog(QWidget* parent) : QDialog(parent) {
    setObjectName(QStringLiteral("gettingStarted"));
    setWindowTitle(tr("Getting started"));
    resize(640, 720);
    auto* lay = new QVBoxLayout(this);
    page_ = new QTextBrowser(this);
    page_->setObjectName(QStringLiteral("gettingStartedPage"));
    page_->setAccessibleName(tr("Getting started"));
    page_->setOpenLinks(false);
    page_->setMarkdown(gettingStartedText());
    lay->addWidget(page_);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(buttons);
    connect(page_, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) { follow(url); });
}

bool GettingStartedDialog::follow(const QUrl& url) {
    if (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http")) return QDesktopServices::openUrl(url);
    if (!url.path().isEmpty() || !url.hasFragment()) return false;
    // A section of the page: the heading whose anchor it is, at the top of the view.
    for (QTextBlock b = page_->document()->begin(); b.isValid(); b = b.next()) {
        if (b.blockFormat().headingLevel() == 0 || headingAnchor(b.text()) != url.fragment()) continue;
        QTextCursor c(b);
        page_->verticalScrollBar()->setValue(page_->verticalScrollBar()->maximum());
        page_->setTextCursor(c);
        page_->ensureCursorVisible();
        return true;
    }
    return false;
}

void showGettingStarted(QWidget* parent) {
    QWidget* top = parent ? parent->window() : nullptr;
    GettingStartedDialog* d = top ? top->findChild<GettingStartedDialog*>() : nullptr;
    if (!d) {
        d = new GettingStartedDialog(top);
        d->setAttribute(Qt::WA_DeleteOnClose);
    }
    d->show();
    d->raise();
    d->activateWindow();
}

}  // namespace montage
