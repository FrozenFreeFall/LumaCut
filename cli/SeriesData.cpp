#include "SeriesData.h"
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <algorithm>
#ifdef LUMA_HAS_QZIP
#include <QtCore/private/qzipreader_p.h>
#include <QXmlStreamReader>
#endif

namespace cli::series {
namespace {
constexpr int maxRows=1000, maxCols=256, maxSize=16*1024*1024;
void ensure(bool test,const QString &message) {
    if (!test) fail("INVALID_TABLE",message);
}
void checkKey(const QString &key) {
    static const QRegularExpression valid(R"(^[\p{L}\p{N}_.-]{1,128}$)");
    ensure(valid.match(key).hasMatch(),"列名仅允许汉字、字母、数字、点、下划线和短横线 "+key.left(128));
}
struct Table {
    QStringList headers;
    QJsonArray rows;
    void append(const QStringList &cells) {
        if (std::all_of(cells.begin(),cells.end(),[](const auto &s){return s.isEmpty();})) return;
        ensure(cells.size()<=maxCols,"最多支持 256 列");
        if (headers.isEmpty()) {
            for (const auto &cell:cells) {
                const auto key=cell.trimmed();
                checkKey(key);
                ensure(!headers.contains(key),"重复的列名 "+key);
                headers.append(key);
            }
            return;
        }
        ensure(cells.size()<=headers.size(),"表格第 "+QString::number(rows.size()+2)+" 行列数超过表头");
        ensure(rows.size()<maxRows,"一批最多 1000 集");
        QJsonObject result;
        for (int i=0;i<cells.size();++i) result.insert(headers.at(i),cells.at(i));
        rows.append(result);
    }
};
QJsonArray csv(const QByteArray &bytes) {
    QStringDecoder utf8(QStringDecoder::Utf8,QStringDecoder::Flag::Stateless);
    const QString text=utf8(bytes);
    ensure(!utf8.hasError() && !text.contains(QChar::Null),"CSV 必须为 UTF-8 文本");
    Table table;
    QStringList cells;
    QString field;
    bool quoted=false,closed=false;
    for (qsizetype i=0;i<=text.size();++i) {
        const QChar c=i<text.size()?text.at(i):QChar('\n');
        if (quoted) {
            if (c!='"') field+=c;
            else if (i+1<text.size() && text.at(i+1)=='"') {field+='"';++i;}
            else {quoted=false;closed=true;}
        } else if (c==',' || c=='\n' || c=='\r') {
            ensure(cells.size()<maxCols,"最多支持 256 列");
            cells.append(field);
            field.clear();closed=false;
            if (c!=',') {
                table.append(cells);
                cells.clear();
                if (c=='\r' && i+1<text.size() && text.at(i+1)=='\n') ++i;
            }
        } else {
            ensure(!closed,"CSV 结束引号后必须为分隔符");
            if (c=='"') {
                ensure(field.isEmpty(),"CSV 字段内的引号必须成对转义");
                quoted=true;
            } else field+=c;
        }
    }
    ensure(!quoted,"CSV 引号未闭合");
    return table.rows;
}
#ifdef LUMA_HAS_QZIP
// Read only the worksheet and shared strings from memory. Never extract ZIP
// paths, follow relationships, run formulas or load linked external files.
QJsonArray workbook(const QString &path) {
    QZipReader zip(path);
    ensure(zip.isReadable() && zip.count()<=2048,"无法读取工作簿，或压缩条目过多");
    auto part=[&](QString name,bool optional=false) -> QByteArray {
        qint64 expected=-1;
        for (const auto &entry:zip.fileInfoList()) if (entry.filePath==name) {
            ensure(expected==-1 && entry.isFile && !entry.isSymLink &&
                   entry.size>=0 && entry.size<=maxSize,"工作簿工作表无效、重复或过大");
            expected=entry.size;
        }
        if (optional && expected==-1) return {};
        ensure(expected>0,"工作簿缺少 "+name);
        auto data=zip.fileData(name);
        ensure(data.size()==expected && !data.contains("<!DOCTYPE"),"工作簿 XML 无效");
        return data;
    };
    auto shared=part("xl/sharedStrings.xml",true);
    QStringList pool;
    if (!shared.isEmpty()) {
        QXmlStreamReader xml(shared);
        while (!xml.atEnd()) {
            xml.readNext();
            ensure(!xml.isDTD(),"不支持带 DTD 的 XML");
            if (xml.isStartElement() && xml.name()==u"si") {
                ensure(pool.size()<maxRows*maxCols,"工作簿文本数量过多");
                pool.append(QString{});
            }
            if (xml.isStartElement() && xml.name()==u"t") {
                ensure(!pool.isEmpty(),"共享文本无效");
                pool.last()+=xml.readElementText();
            }
        }
        ensure(!xml.hasError(),"共享文本格式错误");
    }
    const auto sheet=part("xl/worksheets/sheet1.xml");
    QXmlStreamReader xml(sheet);
    QStringList cells;
    Table table;
    QString value,type;
    int column=-1;
    bool inRow=false;
    qsizetype total=0;
    while (!xml.atEnd()) {
        xml.readNext();
        ensure(!xml.isDTD(),"不支持带 DTD 的 XML");
        if (xml.isStartElement()) {
            if (xml.name()==u"row") {
                ensure(!inRow,"工作簿行嵌套无效");
                cells.clear();inRow=true;
            } else if (xml.name()==u"c") {
                ensure(inRow && column<0,"单元格位置无效");
                column=0;
                const auto ref=xml.attributes().value("r");
                for (const QChar c:ref) {
                    if (c.isDigit()) break;
                    ensure(c>='A' && c<='Z',"单元格地址无效");
                    column=column*26+c.unicode()-'A'+1;
                    ensure(column<=maxCols,"工作簿最多支持 256 列");
                }
                if (ref.isEmpty()) column=int(cells.size())+1;
                ensure(column>cells.size() && column<=maxCols,"工作簿列顺序异常");
                type=xml.attributes().value("t").toString();
                value.clear();
            } else if (column>=0 && (xml.name()==u"v" || xml.name()==u"t")) {
                value+=xml.readElementText();
            } else if (column>=0 && xml.name()==u"f") {
                fail("INVALID_TABLE","XLSX 含公式，请先粘贴为值");
            }
        } else if (xml.isEndElement() && xml.name()==u"c") {
            ensure(column>0 && type!="e","表格中含有错误值");
            if (type=="s") {
                bool ok=false;int id=value.toInt(&ok);
                ensure(ok && id>=0 && id<pool.size(),"共享文本索引无效");
                value=pool.at(id);
            } else if (type=="b") value=(value=="1"?"true":"false");
            total+=value.size();
            ensure(total<=maxSize,"表格数据过大");
            while (cells.size()<column-1) cells.append(QString{});
            cells.append(value);column=-1;
        } else if (xml.isEndElement() && xml.name()==u"row") {
            inRow=false;table.append(cells);
        }
    }
    ensure(!xml.hasError(),"工作表格式错误");
    return table.rows;
}
#endif
const QRegularExpression slot(R"(\{\{\s*([\p{L}\p{N}_.-]{1,128})\s*\}\})");
void collect(const QJsonValue &input,QSet<QString> &keys,int depth) {
    if (depth>48) fail("INVALID_TEMPLATE","模板嵌套太深");
    if (input.isObject()) {
        const auto obj=input.toObject();
        for (auto i=obj.begin();i!=obj.end();++i) collect(i.value(),keys,depth+1);
    } else if (input.isArray()) {
        for (const auto &v:input.toArray()) collect(v,keys,depth+1);
    } else if (input.isString()) {
        const auto text=input.toString();
        auto matches=slot.globalMatch(text);
        while (matches.hasNext()) keys.insert(matches.next().captured(1));
    }
}
QJsonValue expand(const QJsonValue &input,const QJsonObject &vars,int depth,qsizetype &budget) {
    if (depth>48) fail("INVALID_TEMPLATE","模板嵌套太深");
    if (input.isObject()) {
        auto obj=input.toObject();
        for (auto i=obj.begin();i!=obj.end();++i) i.value()=expand(i.value(),vars,depth+1,budget);
        return obj;
    }
    if (input.isArray()) {
        auto array=input.toArray();
        for (int i=0;i<array.size();++i) array[i]=expand(array.at(i),vars,depth+1,budget);
        return array;
    }
    if (!input.isString()) return input;
    const auto text=input.toString();
    auto matches=slot.globalMatch(text);
    if (!matches.hasNext()) return input;
    QString out;
    qsizetype cursor=0;
    while (matches.hasNext()) {
        auto m=matches.next();
        const auto key=m.captured(1);
        const auto v=vars.value(key);
        if (!v.isDouble() && !v.isBool() && (!v.isString() || v.toString().trimmed().isEmpty()))
            fail("MISSING_VARIABLE","模板缺少非空变量 "+key);
        const auto val=v.toVariant().toString();
        if (val.contains(QChar::Null)) fail("INVALID_ARGUMENT","变量含空字符 "+key);
        if ((budget-=val.size())<0) fail("TOO_LARGE","模板替换后内容过大");
        if (m.capturedLength()==text.size()) return v;
        out+=text.mid(cursor,m.capturedStart()-cursor);
        out+=val;
        cursor=m.capturedEnd();
    }
    out+=text.mid(cursor);
    return out;
}
}
QJsonArray readRows(const QString &file) {
    const auto suffix=QFileInfo(file).suffix().toLower();
    QJsonArray rows;
    if (suffix=="xlsx") {
#ifdef LUMA_HAS_QZIP
        const QFileInfo f(file);
        ensure(f.isFile() && f.size()>0 && f.size()<=maxSize,"工作簿无效或超过 16 MiB");
        rows=workbook(file);
#else
        fail("UNSUPPORTED_FORMAT","此构建不支持 XLSX，请导出为 UTF-8 CSV 或 JSON");
#endif
    } else {
        const auto bytes=readFile(file,maxSize);
        if (suffix=="csv") rows=csv(bytes);
        else if (suffix=="json") {
            const auto doc=QJsonDocument::fromJson(bytes);
            rows=doc.isArray()?doc.array():doc.object()["rows"].toArray();
        } else fail("INVALID_TABLE","请提供 .csv、.json 或 .xlsx 数据表");
    }
    ensure(!rows.isEmpty() && rows.size()<=maxRows,"数据表需包含 1 至 1000 行，JSON 使用对象数组");
    for (const auto &v:rows) {
        ensure(v.isObject() && !v.toObject().isEmpty() && v.toObject().size()<=maxCols,"每行须为包含 1 至 256 列的对象");
        for (const auto &key:v.toObject().keys()) checkKey(key);
    }
    return rows;
}
QJsonArray variableNames(const QJsonValue &value) {
    QSet<QString> keys;
    collect(value,keys,0);
    auto names=keys.values();
    names.sort();
    return QJsonArray::fromStringList(names);
}
QJsonValue fill(const QJsonValue &value,const QJsonObject &variables) {
    qsizetype budget=maxSize;
    return expand(value,variables,0,budget);
}
void checkVariables(const QJsonArray &names,const QJsonObject &values) {
    for (const auto &key:names) {
        auto v=values.value(key.toString());
        if (v.isNull() || v.isUndefined() || (v.isString() && v.toString().trimmed().isEmpty()))
            fail("MISSING_VARIABLE","模板缺少非空变量 "+key.toString());
    }
}
} // namespace cli::series
