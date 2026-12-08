// Montage — grading by dragging on the scopes (render/ScopeGrade.h): a drag on the waveform, a parade panel or the
// vectorscope moves the Color Correct of the clip being graded (the selected video clip under the playhead, else the
// shot there), one undo step for the drag. A clip with no Color Correct is given one.
#pragma once

#include <QObject>
#include <QPointF>

#include "core/Model.h"

namespace montage {

class EditorState;
class ScopesWidget;

class ScopeGrading : public QObject {
    Q_OBJECT
public:
    ScopeGrading(EditorState* state, ScopesWidget* scopes, QObject* parent = nullptr);
    // The clip a drag grades now (0: none).
    Id targetClip() const;

private:
    void start();
    void level(int channel, double from, double to);
    void chroma(double luma, QPointF from, QPointF to);
    void end(bool keep);

    EditorState* state_;
    ScopesWidget* scopes_;
    Id clip_ = 0;
    bool active_ = false;
};

}  // namespace montage
