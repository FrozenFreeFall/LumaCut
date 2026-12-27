#include "Editor.h"
#include "MediaReader.h"
#include "Preview.h"
#include "Style.h"
#include "Timeline.h"

#include <QApplication>
#include <QAction>
#include <QPlainTextEdit>
#include <QSettings>
#include <QStandardPaths>
#include <QElapsedTimer>
#include <QDialog>
#include <QPushButton>
#include <QTimer>
#include <QTabWidget>
#include <QKeyEvent>
#include <QLineEdit>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QListWidget>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>

#define CHECK(expr) do { if (!(expr)) { qCritical() << "Check failed:" << #expr << "at" << __LINE__; return 1; } } while (0)

int main(int argc, char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc,argv);
    app.setStyle("Fusion");
    app.setFont(QFont("Microsoft YaHei UI", 10));
    app.setStyleSheet(styleSheet());
    QTemporaryDir dir;
    CHECK(dir.isValid());
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    const auto ffmpeg = toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    const QString source = dir.filePath("色彩练习 01.mp4");
    CHECK(QProcess::execute(ffmpeg, {"-nostdin", "-v", "error", "-f", "lavfi", "-i",
             "testsrc2=size=640x360:rate=25", "-t", "4", "-c:v", "mpeg4", source}) == 0);
    Editor editor;
    editor.setAttribute(Qt::WA_DontShowOnScreen);
    editor.resize(1280,800);
    editor.show();
    app.processEvents();
    if (argc > 1) editor.grab().save(QString::fromLocal8Bit(argv[1]) + "-empty.png");
    auto *list = editor.findChild<QListWidget *>();
    auto *monitor = editor.findChild<Preview *>();
    auto *timeline = editor.findChild<Timeline *>();
    CHECK(list && monitor && timeline);
    editor.openFiles({source});
    QElapsedTimer wait;
    wait.start();
    while (!list->count() && wait.elapsed() < 30000) {
        app.processEvents();
        QThread::msleep(10);
    }
    CHECK(list->count() == 1);
    CHECK(list->item(0)->icon().availableSizes().contains(QSize(240,136)));
    auto key = [&](int k, Qt::KeyboardModifiers modifiers = Qt::ControlModifier) {
        QKeyEvent e(QEvent::KeyPress, k, modifiers);
        QApplication::sendEvent(&editor, &e);
        app.processEvents();
    };
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 4000);
    timeline->seekRequested(1500);
    key(Qt::Key_B);
    CHECK(monitor->position() == 1500);
    key(Qt::Key_D);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 6500);
    key(Qt::Key_Z);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 4000);
    key(Qt::Key_Y);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 6500);
    timeline->moveRequested(2, 0);
    timeline->trimRequested(0, 1700, 3200);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 5500);
    timeline->seekRequested(3200);
    for (auto *line : editor.findChildren<QLineEdit *>()) {
        if (line->maxLength() == 100) {
            line->setText("色彩练习   /   01");
            line->editingFinished();
        }
    }
    wait.restart();
    while (wait.elapsed() < 900) {
        app.processEvents();
        QThread::msleep(15);
    }
    if (argc > 1) CHECK(editor.grab().save(QString::fromLocal8Bit(argv[1]) + "-cut.png"));
    key(Qt::Key_Delete, Qt::NoModifier);
    key(Qt::Key_End, Qt::NoModifier);
    CHECK(monitor->position() == 3000);
    key(Qt::Key_Home,Qt::NoModifier);
    for (int i=0;i<30;++i) key(Qt::Key_Right,Qt::NoModifier);
    CHECK(monitor->position()==1000);
    key(Qt::Key_C);
    key(Qt::Key_End,Qt::NoModifier);
    key(Qt::Key_V);
    key(Qt::Key_End,Qt::NoModifier);
    CHECK(monitor->position()==4500);
    key(Qt::Key_Z);
    key(Qt::Key_Home,Qt::NoModifier);
    bool opened=false;
    for (auto *button : editor.findChildren<QPushButton *>()) {
        if (button->text()!="画面 · 关键帧") continue;
        QTimer::singleShot(400,&editor,[&]{
            auto *dialog=qobject_cast<QDialog *>(app.activeModalWidget());
            if (!dialog) return;
            auto *pages=dialog->findChild<QTabWidget *>();
            opened=pages && pages->count()==4;
            if (argc>1) dialog->grab().save(QString::fromLocal8Bit(argv[1])+"-fx.png");
            dialog->reject();
        });
        button->click();
        break;
    }
    CHECK(opened);

    // T1 captions are listed in timeline order. A batch correction is one undo step.
    Project subtitles;
    Clip cue;
    cue.media = {"", 604800000, 0, 0, false, MediaKind::Text};
    cue.outMs = 1000;
    cue.track = 3;
    cue.startMs = 2000;
    cue.caption = "测试乙";
    subtitles.clips.append(cue);
    cue.startMs = 0;
    cue.caption = "测试甲";
    subtitles.clips.append(cue);
    cue.track = 4;
    subtitles.clips.append(cue);
    QString error;
    const auto path = dir.filePath("校对.lcproj");
    CHECK(subtitles.save(path,error));
    Editor textEditor;
    textEditor.setAttribute(Qt::WA_DontShowOnScreen);
    textEditor.show();
    textEditor.openFiles({path});
    auto *proofread = textEditor.findChild<QAction *>("proofread");
    CHECK(proofread);
    auto review = [&](bool apply, const QString &first, const QString &second) {
        bool ok = false;
        QTimer::singleShot(0, &textEditor, [&] {
            auto *d = qobject_cast<QDialog *>(app.activeModalWidget());
            if (!d) return;
            auto *rows = d->findChild<QListWidget *>("cueList");
            auto *edit = d->findChild<QPlainTextEdit *>("cueEditor");
            auto *search = d->findChild<QLineEdit *>("cueQuery");
            auto *replace = d->findChild<QLineEdit *>("cueReplacement");
            auto *all = d->findChild<QPushButton *>("replaceAll");
            auto *accept = d->findChild<QPushButton *>("accent");
            if (!rows || !edit || !search || !replace || !all || !accept || rows->count() != 2)
                return d->reject();
            rows->setCurrentRow(0);
            if (edit->toPlainText() != first) return d->reject();
            rows->setCurrentRow(1);
            if (edit->toPlainText() != second || accept->isEnabled()) return d->reject();
            if (apply) {
                search->setText("测试");
                replace->setText("校正");
                all->click();
                if (edit->toPlainText() != "校正乙") return d->reject();
                rows->setCurrentRow(0);
                if (edit->toPlainText() != "校正甲") return d->reject();
                edit->clear();
                if (accept->isEnabled()) return d->reject();
                edit->setPlainText("校正甲\n译文");
                if (!accept->isEnabled()) return d->reject();
                ok = true;
                accept->click();
            } else {
                edit->setPlainText("取消后不应生效");
                ok = true;
                d->reject();
            }
        });
        proofread->trigger();
        return ok;
    };
    CHECK(review(true, "测试甲", "测试乙"));
    CHECK(review(false, "校正甲\n译文", "校正乙"));
    CHECK(review(false, "校正甲\n译文", "校正乙"));
    QKeyEvent undo(QEvent::KeyPress, Qt::Key_Z, Qt::ControlModifier);
    QApplication::sendEvent(&textEditor, &undo);
    CHECK(review(false, "测试甲", "测试乙"));

    Project sample;
    Clip first;
    first.media={source,4000,640,360,true};
    first.outMs=2000;
    Clip second=first;
    second.id="second"; second.inMs=2000; second.outMs=4000;
    cue.startMs=0; cue.track=3; cue.outMs=2000;
    sample.library={first.media}; sample.clips={first,second,cue};
    Project snapshot;
    QObject::connect(timeline,&Timeline::editRequested,[&](const Project &next,int,qint64,const QString &){
        snapshot=next;
    });
    auto readProject=[&]{
        QKeyEvent mark(QEvent::KeyPress,Qt::Key_M,Qt::NoModifier);
        QApplication::sendEvent(timeline,&mark);
        return snapshot;
    };
    timeline->editRequested(sample,0,0,"copy fixture");
    timeline->setSelections({0,2});
    key(Qt::Key_D);
    auto copy=readProject();
    CHECK(copy.clips.size()==5);
    CHECK(copy.clips[copy.indexAt(2000)].inMs==0);
    int countAtTwo=0;
    for (const auto &c:std::as_const(copy.clips))
        if (c.track==3 && c.startMs==2000) ++countAtTwo;
    CHECK(countAtTwo==1);
    sample.ripple=true;
    sample.clips[2].startMs=2000;
    timeline->editRequested(sample,0,0,"ripple fixture");
    key(Qt::Key_Delete,Qt::NoModifier);
    auto after=readProject();
    CHECK(after.clips.size()==2 && after.clips[1].startMs==0);
    timeline->editRequested(sample,0,2500,"split fixture");
    auto *splitAll=editor.findChild<QAction *>("splitAll");
    CHECK(splitAll);
    splitAll->trigger();
    auto splitProject=readProject();
    CHECK(splitProject.clips.size()==5 && splitProject.mainDuration()==4000);
    CHECK(splitProject.clips.last().startMs==2500);

    // Source viewer inserts only the chosen interval and overwrites without
    // shortening the main sequence or moving an existing subtitle.
    auto *sourceTrim=editor.findChild<QAction *>("sourceTrim");
    CHECK(sourceTrim);
    timeline->editRequested(sample,0,1000,"source fixture");
    bool applied=false;
    QTimer::singleShot(0,&editor,[&]{
        auto *dialog=qobject_cast<QDialog *>(app.activeModalWidget());
        if (!dialog) return;
        auto *in=dialog->findChild<QDoubleSpinBox *>("sourceI");
        auto *out=dialog->findChild<QDoubleSpinBox *>("sourceO");
        auto *mode=dialog->findChild<QComboBox *>("sourceMode");
        auto *apply=dialog->findChild<QPushButton *>("sourceApply");
        if (!in || !out || !mode || !apply) return dialog->reject();
        in->setValue(2.);
        out->setValue(3.);
        mode->setCurrentIndex(1);
        apply->click();
        applied=dialog->result()==QDialog::Accepted;
        if (!applied) dialog->reject();
    });
    sourceTrim->trigger();
    CHECK(applied);
    const auto overwritten=readProject();
    CHECK(overwritten.mainDuration()==4000);
    CHECK(overwritten.clips[overwritten.indexAt(1000)].inMs==2000);
    CHECK(overwritten.clips.last().startMs==2000);

    // Replacement keeps target duration and effects, including keyframes.
    sample.clips[0].brightness=.25;
    sample.clips[0].transition="slideleft";
    sample.clips[0].keys={{500,.25,0,1.5,0,1,1}};
    timeline->editRequested(sample,0,0,"replace fixture");
    auto replaceWith=[&](double stop) {
        applied=false;
        QTimer::singleShot(0,&editor,[&]{
            auto *dialog=qobject_cast<QDialog *>(app.activeModalWidget());
            if (!dialog) return;
            dialog->findChild<QDoubleSpinBox *>("sourceI")->setValue(1.);
            dialog->findChild<QDoubleSpinBox *>("sourceO")->setValue(stop);
            dialog->findChild<QComboBox *>("sourceMode")->setCurrentIndex(2);
            dialog->findChild<QPushButton *>("sourceApply")->click();
            applied=dialog->result()==QDialog::Accepted;
            if (!applied) dialog->reject();
        });
        sourceTrim->trigger();
    };
    replaceWith(2.);
    CHECK(!applied && readProject().clips.first().inMs==0);
    replaceWith(3.);
    CHECK(applied);
    auto replaced=readProject();
    CHECK(replaced.mainDuration()==4000 && replaced.clips.front().inMs==1000);
    CHECK(replaced.clips.first().brightness==.25 && replaced.clips.first().transition=="slideleft");
    CHECK(replaced.clips.first().keys.first().ms==500 && replaced.clips.first().keys.first().scale==1.5);

    auto *group=editor.findChild<QAction *>("group");
    auto *detach=editor.findChild<QAction *>("ungroup");
    CHECK(group && detach);
    timeline->editRequested(sample,1,2000,"group fixture");
    timeline->setSelections({1,2});
    group->trigger();
    const auto grouped=readProject();
    CHECK(!grouped.clips.at(1).groupId.isEmpty() && grouped.clips.at(1).groupId==grouped.clips.at(2).groupId);
    timeline->setSelection(2);
    CHECK(timeline->selectedIndices().size()==2);
    detach->trigger();
    const auto ungrouped=readProject();
    CHECK(ungrouped.clips.at(1).groupId.isEmpty() && ungrouped.clips.at(2).groupId.isEmpty());

    QSet<QString> reserved={"Ctrl+Z","Ctrl+Y","Ctrl+X","Ctrl+V","Ctrl+C","Ctrl+A","Ctrl+B","Ctrl+D","Ctrl+Left","Ctrl+Right"};
    for (const auto *action:editor.actions()) {
        const auto shortcut=action->shortcut().toString(QKeySequence::PortableText);
        if (shortcut.isEmpty()) continue;
        CHECK(!reserved.contains(shortcut));
        reserved.insert(shortcut);
    }

    auto *compound=editor.findChild<QAction *>("compound");
    auto *editCompound=editor.findChild<QAction *>("openCompound");
    auto *ungroup=editor.findChild<QAction *>("unpackCompound");
    CHECK(compound && editCompound && ungroup);
    timeline->editRequested(sample,1,2000,"compound fixture");
    timeline->setSelections({1,2});
    compound->trigger();
    applied=false;
    QTimer::singleShot(0,&editor,[&]{
        auto *dialog=qobject_cast<QDialog *>(app.activeModalWidget());
        if (!dialog) return;
        auto *child=dialog->findChild<Editor *>();
        auto *apply=dialog->findChild<QPushButton *>("applyCompound");
        if (!child || !apply) return dialog->reject();
        auto *inside=child->findChild<Timeline *>();
        if (!inside) return dialog->reject();
        inside->trimRequested(0,2000,3500);
        apply->click();
        applied=dialog->result()==QDialog::Accepted;
        if (!applied) dialog->reject();
    });
    editCompound->trigger();
    CHECK(applied);
    auto nested=readProject();
    CHECK(nested.mainDuration()==3500 && nested.clips.size()==3);
    CHECK(!nested.clips.at(1).compoundId.isEmpty() && nested.clips.at(1).compoundId==nested.clips.at(2).compoundId);
    ungroup->trigger();
    auto expanded=readProject();
    CHECK(expanded.clips.at(1).compoundId.isEmpty() && expanded.clips.at(2).compoundId.isEmpty());

    auto *copyAttributes=editor.findChild<QAction *>("copyAttributes");
    auto *pasteAttributes=editor.findChild<QAction *>("pasteAttributes");
    CHECK(copyAttributes && pasteAttributes);
    sample.clips[0].brightness=.3;
    sample.clips[0].volume=.4;
    timeline->editRequested(sample,0,0,"attributes fixture");
    copyAttributes->trigger();
    timeline->selectionRequested(1);
    QTimer::singleShot(0,&editor,[&]{
        auto *dialog=qobject_cast<QDialog *>(app.activeModalWidget());
        if (!dialog) return;
        auto *color=dialog->findChild<QCheckBox *>("apply_color");
        auto *audio=dialog->findChild<QCheckBox *>("apply_audio");
        if (!color || !audio) return dialog->reject();
        color->setChecked(true);
        audio->setChecked(false);
        dialog->accept();
    });
    pasteAttributes->trigger();
    auto pasted=readProject();
    CHECK(pasted.clips.at(1).brightness==.3 && pasted.clips.at(1).volume==1.);
    return 0;
}
