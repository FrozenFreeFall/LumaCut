#include "SubtitleTools.h"
#include "Transcribe.h"
#include "Editor.h"
#include <QApplication>
#include <QAction>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStandardPaths>
#include <QSettings>
#include <QTimer>
#include <QDebug>
#include <QFile>
#include <QTemporaryDir>
#define CHECK(expr) do { if (!(expr)) { qCritical() << __LINE__ << #expr; return 1; } } while (0)

int main(int argc,char **argv) {
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    Project project;
    Clip cue;
    cue.media={"",604800000,0,0,false,MediaKind::Text};
    cue.track=3;cue.outMs=1400;cue.startMs=100;
    cue.caption="测试,字幕";
    auto title=cue;
    title.track=4;
    title.caption="TITLE";
    auto layer=cue;
    layer.fx["adjustment"]=true;layer.caption="LAYER";
    project.clips={cue,title,layer};
    QString error;
    for(const auto &ext:QStringList{"srt","ass","vtt","txt","lrc"}) {
        QString path=temp.filePath("输出."+ext);
        CHECK(writeSubtitles(path,project,error));
        QVector<Clip> read;
        CHECK(readSubtitles(path,read,error));
        CHECK(read.size()==1 && read.first().caption==cue.caption);
        if(ext!="txt") CHECK(read.first().startMs==100);
        if(ext!="txt" && ext!="lrc") CHECK(read.first().duration()==1400);
        // A specific track is an explicit export, even when hidden for preview.
        // "All visible" must skip hidden cues and include the visible title.
        project.tracks[3].hidden=true;
        CHECK(writeSubtitles(path,project,error,3));
        CHECK(readSubtitles(path,read,error) && read.size()==1 && read.first().caption==cue.caption);
        CHECK(writeSubtitles(path,project,error,-1));
        CHECK(readSubtitles(path,read,error) && read.size()==1 && read.first().caption==title.caption);
        project.tracks[3].hidden=false;
    }
    const auto all=temp.filePath("all.srt");
    CHECK(writeSubtitles(all,project,error,-1));
    QVector<Clip> read;
    CHECK(readSubtitles(all,read,error) && read.size()==2);
    cue.fx["glyphMs"]=QVariantList{0,200,250,900,1300};
    const auto parts=splitCaption(cue,{3});
    CHECK(parts.size()==2 && parts.first().caption=="测试," && parts.last().caption=="字幕");
    CHECK(parts.last().startMs==1000 && parts.last().duration()==500 && parts.first().duration()==900);
    CHECK(parts.last().fx.value("glyphMs").toList().last().toLongLong()==400);
    CHECK(parts.first().id!=parts.last().id);
    CHECK(!captionBreaks("一句话，一句话。第二句话。",7).isEmpty());
    auto generated=cue;generated.fx["asr"]=true;
    generated.caption="ASR";
    generated.startMs=400;generated.outMs=600;
    TranscribeRegion region{300,1100,true};
    CHECK(replaceTranscription(project,{generated},region)<0);
    CHECK(project.clips.size()==3 && project.clips.first().caption==cue.caption);
    region.protectManual=false;
    CHECK(replaceTranscription(project,{generated},region)==4);
    CHECK(project.clips.size()==5 && project.clips.first().duration()==200 && project.clips[1].startMs==1100);
    region.protectManual=true;
    CHECK(replaceTranscription(project,{generated},region)==4 && project.clips.size()==5);
    CHECK(project.clips.last().caption=="ASR");
    QStandardPaths::setTestModeEnabled(true);
    app.setApplicationName(QFileInfo(temp.path()).fileName());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    Editor editor;
    editor.setAttribute(Qt::WA_DontShowOnScreen);
    editor.show();
    Project transcript;
    transcript.clips={cue,title};
    const auto path=temp.filePath("字幕.lcproj");
    CHECK(transcript.save(path,error));
    editor.openFiles({path});
    auto *action=editor.findChild<QAction *>("proofread"); CHECK(action);
    bool checked=false;
    QTimer::singleShot(0,&editor,[&] {
        auto *d=qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if(!d) return;
        auto *list=d->findChild<QListWidget *>("cueList");
        auto *edit=d->findChild<QPlainTextEdit *>("cueEditor");
        auto *end=d->findChild<QDoubleSpinBox *>("cueEnd");
        auto *apply=d->findChild<QPushButton *>("accent");
        if(!list || !edit || !end || !apply) return d->reject();
        auto cursor=edit->textCursor();cursor.setPosition(3);edit->setTextCursor(cursor);
        for(auto *b:d->findChildren<QPushButton *>()) if(b->text()=="光标处分句") b->click();
        if(list->count()!=2 || qAbs(end->value()-1.0)>.0001) return d->reject();
        for(auto *b:d->findChildren<QPushButton *>()) if(b->text()=="合并下句") b->click();
        if(list->count()!=1 || qAbs(end->value()-1.5)>.0001) return d->reject();
        end->setValue(.05);
        if(apply->isEnabled()) return d->reject();
        end->setValue(1.9);
        if(!apply->isEnabled()) return d->reject();
        checked=true;
        apply->click();
    });
    action->trigger();
    CHECK(checked);
    return 0;
}
