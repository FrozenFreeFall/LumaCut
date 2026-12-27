#include "SubtitleTools.h"
#include "Editor.h"
#include "Preview.h"
#include <QFileDialog>
#include <QFontDatabase>
#include <QFontDialog>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QTextBoundaryFinder>
#include <QUuid>
#include <algorithm>

namespace {
qint64 parseTime(const QString &value) {
    static const QRegularExpression rx(R"(^(?:(\d{1,5}):)?(\d{1,7}):([0-5]\d)(?:[.,](\d{1,3}))?$)");
    const auto m=rx.match(value.trimmed());
    if(!m.hasMatch()) return -1;
    return ((m.captured(1).toLongLong()*60+m.captured(2).toLongLong())*60+m.captured(3).toInt())*1000+
           m.captured(4).leftJustified(3,'0').toInt();
}

bool appendCue(QVector<Clip> &cues, qint64 a, qint64 b, const QString &text) {
    if(a<0 || a>315360000000LL || b<=a || b-a>604800000 || text.trimmed().isEmpty() ||
       text.size()>16384 || cues.size()>=100000) return false;
    Clip c;
    c.media={"",604800000,0,0,false,MediaKind::Text};
    c.track=3; c.y=.34; c.caption=text.trimmed(); c.startMs=a; c.outMs=b-a;
    cues.append(c);
    return true;
}

QJsonObject styleOf(const Clip &c) {
    return {{"font",c.font},{"size",c.fontSize},{"textColor",c.textColor},{"outline",c.outline},
        {"outlineColor",c.outlineColor},{"background",c.textBackground},{"shadow",c.shadow},
        {"highlight",c.highlight},{"animation",c.animation}};
}

bool applyStyle(const QJsonObject &s,Clip &c) {
    if(!s["font"].isString() || s["font"].toString().size()>256) return false;
    c.font=s["font"].toString(); c.fontSize=s["size"].toInt();
    c.textColor=s["textColor"].toString(); c.outline=s["outline"].toInt();
    c.outlineColor=s["outlineColor"].toString(); c.textBackground=s["background"].toString();
    c.shadow=s["shadow"].toBool(); c.highlight=s["highlight"].toBool(); c.animation=s["animation"].toString();
    return c.fontSize>=0 && c.fontSize<=500 && c.outline>=0 && c.outline<=40 &&
        QColor(c.textColor).isValid() && QColor(c.outlineColor).isValid() && QColor(c.textBackground).isValid()
        && QStringList{"","fade","slide","zoom","typewriter","scroll","bounce"}.contains(c.animation);
}
}

bool readSubtitles(const QString &path,QVector<Clip> &result,QString &error) {
    const auto kind=QFileInfo(path).suffix().toLower();
    if(kind=="srt") return readSrt(path,result,error);
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly)) {error=f.errorString(); return false;}
    if(f.size()>16*1024*1024) {error="字幕超过 16 MB"; return false;}
    const auto data=QString::fromUtf8(f.readAll()).replace("\r\n","\n").replace('\r','\n').trimmed();
    QVector<Clip> cues;
    error="字幕时间或内容无效，请使用 UTF-8 编码";
    if(kind=="vtt") {
        const auto blocks=data.split(QRegularExpression("\\n[ \\t]*\\n+"),Qt::SkipEmptyParts);
        for(const auto &block:blocks) {
            if(block.startsWith("NOTE") || block.startsWith("WEBVTT") || block.startsWith("STYLE")) continue;
            const auto lines=block.split('\n');
            int i=lines.value(0).contains("-->")?0:1;
            const auto times=lines.value(i).split("-->");
            if(times.size()!=2) continue;
            auto text=lines.mid(i+1).join("\n").remove(QRegularExpression("<[^>]*>"));
            text.replace("&lt;","<").replace("&gt;",">").replace("&amp;","&");
            if(!appendCue(cues,parseTime(times.first()),parseTime(times.last().trimmed().section(' ',0,0)),text)) return false;
        }
    } else if(kind=="ass" || kind=="ssa") {
        int start=1,end=2,value=9;
        bool events=false;
        for(const auto &line:data.split('\n')) {
            if(line.trimmed().startsWith("[")) events=line.trimmed().compare("[Events]",Qt::CaseInsensitive)==0;
            if(events && line.startsWith("Format:",Qt::CaseInsensitive)) {
                auto names=line.mid(7).toLower().remove(' ').split(',');
                start=int(names.indexOf("start")); end=int(names.indexOf("end")); value=int(names.indexOf("text"));
            }
            if(!line.startsWith("Dialogue:",Qt::CaseInsensitive)) continue;
            const auto parts=line.mid(9).split(',');
            if(value<=qMax(start,end) || start<0 || end<0 || value>=parts.size()) return false;
            auto text=parts.mid(value).join(",").remove(QRegularExpression(R"(\{\\[^}]*\})"));
            text.replace("\\N","\n").replace("\\n","\n").replace("\\h"," ");
            if(!appendCue(cues,parseTime(parts.at(start)),parseTime(parts.at(end)),text)) return false;
        }
    } else if(kind=="lrc") {
        static const QRegularExpression pattern(R"(\[(\d+:[0-5]\d(?:[.]\d{1,3})?)\])");
        auto shift=QRegularExpression(R"(\[offset:([+-]?\d+)\])",QRegularExpression::CaseInsensitiveOption)
            .match(data).captured(1).toInt();
        for(auto line:data.split('\n')) {
            auto matches=pattern.globalMatch(line);
            auto text=QString(line).remove(pattern).trimmed();
            if(text.isEmpty()) continue;
            while(matches.hasNext()) {
                auto start=parseTime(matches.next().captured(1));
                if(start<0) return false;
                start=qMax<qint64>(0,start+shift);
                if(!appendCue(cues,start,start+3000,text)) return false;
            }
        }
        std::stable_sort(cues.begin(),cues.end(),[](const Clip &a,const Clip &b){return a.startMs<b.startMs;});
        for(int i=1;i<cues.size();++i)
            cues[i-1].outMs=qBound<qint64>(1LL,cues.at(i).startMs-cues.at(i-1).startMs,604800000LL);
    } else if(kind=="txt") {
        qint64 ms=0;
        for(const auto &text:data.split('\n')) {
            if(text.trimmed().isEmpty()) continue;
            const auto span=qBound<qint64>(1200LL,text.size()*180,10000LL);
            if(!appendCue(cues,ms,ms+span,text)) return false;
            ms+=span;
        }
    }
    if(cues.isEmpty()) return false;
    result=std::move(cues); error.clear(); return true;
}

bool writeSubtitles(const QString &path,const Project &project,QString &error,int track) {
    const auto kind=QFileInfo(path).suffix().toLower();
    if(kind=="srt") return writeSrt(path,project,error,track);
    const auto rows=project.subtitleRows(track);
    if(rows.isEmpty()) {error="没有可导出的字幕";return false;}
    QSaveFile f(path);
    if(!f.open(QIODevice::WriteOnly)) { error=f.errorString();return false; }
    QTextStream out(&f);
    out.setEncoding(QStringConverter::Utf8);
    if(kind=="vtt") out<<"WEBVTT\n\n";
    if(kind=="ass") out<<"[Script Info]\nScriptType: v4.00+\nPlayResX: 1920\nPlayResY: 1080\n\n"
        "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
        "Style: Default,Microsoft YaHei UI,50,&H00FFFFFF,&H000000FF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,1,2,1,2,40,40,65,1\n\n"
        "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
    for(const auto &row:std::as_const(rows)) {
        const auto &c=project.clips.at(row.second);
        const auto a=row.first,b=a+c.duration();
        QString text=c.caption;
        if(kind=="vtt") out<<timeCode(a)<<" --> "<<timeCode(b)<<"\n"<<text.toHtmlEscaped()<<"\n\n";
        else if(kind=="ass") out<<"Dialogue: 0,"<<timeCode(a).chopped(1)<<","<<timeCode(qMax(a+10,b)).chopped(1)
            <<",Default,,0,0,0,,"<<text.replace('\n',"\\N")<<"\n";
        else if(kind=="lrc") out<<"["<<QString::number(a/60000).rightJustified(2,'0')<<":"<<timeCode(a).right(6)
            <<"]"<<text.simplified()<<"\n";
        else if(kind=="txt") out<<text.simplified()<<"\n";
        else {error="不支持的字幕格式";return false;}
    }
    out.flush();
    if(out.status()!=QTextStream::Ok || !f.commit()) {error=f.errorString();return false;}
    error.clear();return true;
}

QVector<int> captionBreaks(const QString &text,int limit) {
    QVector<int> result;
    limit=qMax(2,limit);
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme,text);
    int start=0,last=0;
    const QString punctuation="，。！？；、,.!?;：:\n ";
    for(auto i=finder.toNextBoundary();i>0 && i<text.size();i=finder.toNextBoundary()) {
        if(punctuation.contains(text.at(i-1))) last=int(i);
        if(i-start>=limit || (i-start>=limit/2 && QString("。！？!?；\n").contains(text.at(i-1)))) {
            start=last-start>=limit/2?last:int(i);
            result<<start;
        }
    }
    return result;
}

QVector<Clip> splitCaption(const Clip &cue,const QVector<int> &boundaries) {
    if(boundaries.isEmpty() || cue.caption.isEmpty()) return {cue};
    auto cuts=boundaries; cuts<<int(cue.caption.size());
    auto times=cue.fx.value("glyphMs").toList();
    int start=0,visible=0;
    qint64 elapsed=0;
    QVector<Clip> result;
    for(int end:std::as_const(cuts)) {
        if(end<=start || end>cue.caption.size() || (end<cue.caption.size() && cue.caption.at(end).isLowSurrogate())) return {cue};
        auto c=cue;
        c.caption=cue.caption.mid(start,end-start).trimmed();
        if(c.caption.isEmpty()) return {cue};
        const int first=visible;
        for(auto ch:c.caption) if(!ch.isSpace()) ++visible;
        const qint64 next=end==cue.caption.size()?cue.duration():qBound<qint64>(elapsed+1,
            visible<times.size()?times.at(visible).toLongLong():cue.duration()*end/cue.caption.size(),cue.duration());
        if(next<=elapsed) return {cue};
        c.inMs=0; c.outMs=next-elapsed; c.startMs=cue.startMs+elapsed; c.speed=1;
        if(start) c.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
        c.fx.remove("asr"); c.fx.remove("glyphMs");
        if(visible<=times.size()) {
            QVariantList stamps;
            for(int k=first;k<visible;++k) stamps<<qBound<qint64>(0,times.at(k).toLongLong()-elapsed,c.outMs-1);
            c.fx["glyphMs"]=stamps;
        }
        result<<c;
        elapsed=next; start=end;
    }
    return result;
}

void installSubtitleTools(Editor *editor,QMenu *menu) {
    auto *styles=menu->addMenu("字幕样式与字体");
    styles->addAction("将所选文字样式保存为模板…",editor,[editor] {
        const int i=editor->selected;
        if(i<0 || !editor->project.clips.at(i).isText()) return editor->notice("请先选择文字");
        const auto file=QFileDialog::getSaveFileName(editor,"保存字幕模板","字幕样式.json","JSON (*.json)");
        if(file.isEmpty()) return;
        QSaveFile f(file);
        const auto data=QJsonDocument(styleOf(editor->project.clips.at(i))).toJson();
        if(!f.open(QIODevice::WriteOnly) || f.write(data)!=data.size() || !f.commit())
            QMessageBox::warning(editor,"保存失败",f.errorString());
    });
    styles->addAction("从模板应用到所选文字…",editor,[editor] {
        const auto file=QFileDialog::getOpenFileName(editor,"导入字幕模板",{},"JSON (*.json)");
        if(file.isEmpty()) return;
        QFile f(file);
        if(!f.open(QIODevice::ReadOnly) || f.size()>65536) return editor->notice("无法读取样式模板");
        const auto s=QJsonDocument::fromJson(f.readAll()).object();
        auto next=editor->project; int first=-1;
        for(int i:editor->selection()) {
            if(!editor->editable(i) || !next.clips.at(i).isText() || (next.clips.at(i).fx.value("adjustment").toBool() || next.clips.at(i).fx.contains("shape"))) continue;
            if(!applyStyle(s,next.clips[i])) return editor->notice("样式模板格式无效");
            if(first<0) first=i;
        }
        if(first<0) return editor->notice("请先选择未锁定的文字");
        editor->change(next,first,next.startOf(first),"已套用字幕样式");
    });
    const auto paths=QSettings().value("subtitles/fonts").toStringList();
    for(const auto &path:paths) if(QFileInfo::exists(path)) QFontDatabase::addApplicationFont(path);
    styles->addAction("导入字体…",editor,[editor] {
        auto files=QFileDialog::getOpenFileNames(editor,"为本应用加载本地字体",{},"字体 (*.ttf *.otf *.ttc)");
        auto saved=QSettings().value("subtitles/fonts").toStringList();
        QStringList loaded;
        for(const auto &path:std::as_const(files)) {
            auto id=QFontDatabase::addApplicationFont(path);
            if(id<0) continue;
            loaded<<QFontDatabase::applicationFontFamilies(id);
            if(!saved.contains(path)) saved<<path;
        }
        QSettings().setValue("subtitles/fonts",saved);
        if(!files.isEmpty()) editor->notice(loaded.isEmpty()?"字体加载失败":"已加载 "+loaded.join("、"));
    });
    styles->addAction("字体预览与替换…",editor,[editor] {
        int i=editor->selected;
        if(!editor->editable(i) || !editor->project.clips.at(i).isText()) return editor->notice("请先选择文字");
        const auto &c=editor->project.clips.at(i);
        bool ok=false;
        auto font=QFontDialog::getFont(&ok,QFont(c.font,c.fontSize?c.fontSize:48),editor,"预览字体");
        if(!ok) return;
        auto next=editor->project;
        next.clips[i].font=font.family();next.clips[i].fontSize=qBound(1,font.pointSize(),500);
        editor->change(next,i,next.startOf(i),"已更换字体");
    });
    styles->addAction("检查工程缺失字体",editor,[editor] {
        QStringList missing;
        const auto fonts=QFontDatabase::families();
        for(const auto &c:std::as_const(editor->project.clips)) if(!c.caption.isEmpty() &&
            !fonts.contains(c.font,Qt::CaseInsensitive) && !missing.contains(c.font)) missing<<c.font;
        QMessageBox::information(editor,"字体检查",missing.isEmpty()?"工程字体均已加载":"以下字体将回退到系统字体\n"+missing.join("\n"));
    });
    menu->addAction("导入独立译文轨（单独设置样式）…",editor,[editor] {
        auto next=editor->project;
        QStringList labels; QVector<int> ids;
        for(int i=4;i<next.tracks.size();++i) if(next.trackKind(i)==1 && !next.tracks.at(i).locked) {
            labels<<QString("%1 · %2").arg(i+1).arg(next.tracks.at(i).name); ids<<i;
        }
        if(ids.isEmpty()) return editor->notice("请先解锁标题轨或添加新的文字轨");
        bool ok=false;
        const auto label=QInputDialog::getItem(editor,"译文轨","译文按文件时间码放在原文上方，可通过文字样式单独编辑",labels,0,false,&ok);
        if(!ok) return;
        const auto path=QFileDialog::getOpenFileName(editor,"选择译文",{},"字幕 (*.srt *.vtt *.ass *.lrc)");
        if(path.isEmpty()) return;
        QVector<Clip> cues;
        QString error;
        if(!readSubtitles(path,cues,error)) return editor->notice(error);
        for(auto &c:cues) { c.track=ids[labels.indexOf(label)]; c.y=.24; c.fontSize=40; c.textColor="#ffda89"; }
        int first=int(next.clips.size());
        next.clips+=cues;
        editor->change(next,first,next.startOf(first),"已导入独立译文轨");
    });
}
