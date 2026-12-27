#pragma once
#include "Cli.h"

namespace cli {
int serveMcp(const Registry &,QStringList,QString,bool,void (*)(const QJsonObject &));
}
