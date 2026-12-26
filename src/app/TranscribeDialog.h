// Montage — speech-to-text for media in the bin: choose a model and language,
// download the model on first use, transcribe in the background and keep the
// word-timed transcript on the media item.
#pragma once

#include <QDialog>

#include "core/Model.h"
#include "media/Transcriber.h"

class QCheckBox;
class QComboBox;
class QLabel;

namespace montage {

class EditorState;

class TranscribeDialog : public QDialog {
    Q_OBJECT
public:
    explicit TranscribeDialog(int mediaCount, QWidget* parent = nullptr);
    TranscribeOptions options() const;

private:
    void updateState();

    QComboBox* model_;
    QComboBox* language_;
    QCheckBox* translate_;
    QCheckBox* speakers_;
    QComboBox* speakerCount_;
    QLabel* note_;
};

// Transcribes the media (downloading the model first if needed) behind a
// progress dialog and stores the transcripts as one undoable edit.
void startTranscription(EditorState* state, const std::vector<Id>& media, const TranscribeOptions& options,
                        QWidget* parent);

// Asks for a file and writes the media's transcript as SRT, WebVTT, text or JSON.
void exportTranscript(const EditorState* state, const MediaItem& media, QWidget* parent);

}  // namespace montage
