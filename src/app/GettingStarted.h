// Montage — Help › Getting started in Simple mode: the page docs/getting-started.md, built in, with its links to its
// own sections followed in place and links to the web opened in the browser.
#pragma once

#include <QDialog>
#include <QString>
#include <QUrl>

class QTextBrowser;

namespace montage {

class GettingStartedDialog : public QDialog {
    Q_OBJECT
public:
    explicit GettingStartedDialog(QWidget* parent = nullptr);
    QTextBrowser* page() const { return page_; }
    // Follows a link as a click does: "#section" scrolls to that heading (true when there is one); a web address
    // opens in the browser.
    bool follow(const QUrl& url);

private:
    QTextBrowser* page_;
};

// The page's text (Markdown) as built in.
QString gettingStartedText();
// The anchor a heading gets ("Make a video in four steps" -> "make-a-video-in-four-steps"), as GitHub makes them.
QString headingAnchor(const QString& heading);
// Shows it (one at a time, raised when already open).
void showGettingStarted(QWidget* parent);

}  // namespace montage
