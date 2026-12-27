#pragma once
#include "Cli.h"

namespace cli::series {
// Parse a bounded UTF-8 table. Row 1 supplies the column names.
QJsonArray readRows(const QString &file);
QJsonArray variableNames(const QJsonValue &value);
QJsonValue fill(const QJsonValue &value,const QJsonObject &variables);
void checkVariables(const QJsonArray &names,const QJsonObject &values);
}
