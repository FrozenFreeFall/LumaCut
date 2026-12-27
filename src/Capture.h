#pragma once

#include <QString>
class QWidget;
class Preview;

// Opens the recording controls. Nothing is captured until the user selects
// a destination and starts recording. Returns an empty path on cancellation.
QString captureMedia(QWidget *parent);
QString captureNarration(QWidget *parent,Preview *preview);
