#pragma once
#include "Cli.h"
class Editor;
class QMenu;
void installLiveBridge(Editor *,QMenu *);
namespace cli {
QJsonObject projectDiff(const Project &before,const Project &after);
void identifyMedia(Context &ctx);
}
