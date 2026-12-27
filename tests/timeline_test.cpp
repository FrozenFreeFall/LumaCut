#include "Timeline.h"
#include "EditOps.h"
#include <QApplication>
#include <QKeyEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QScrollBar>
#include <QTemporaryFile>
#include <QUrl>
#include <QDebug>

#define CHECK(expr) do { if (!(expr)) { qCritical() << "Check failed:" << #expr << "at" << __LINE__; return 1; } } while (0)

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc,argv);
    Timeline timeline;
    timeline.setAttribute(Qt::WA_DontShowOnScreen);
    timeline.resize(1000,670);
    timeline.show();
    app.processEvents();
    Project p;
    Clip a;
    a.media = Media{"main.mp4",10000,640,360,true};
    a.outMs = 8000;
    Clip b = a;
    b.track = 1;
    b.startMs = 1000;
    b.outMs = 3000;
    b.transition = "slideleft";
    p.clips = {a,b};
    timeline.setProject(p);
    QImage thumbnail(160,90,QImage::Format_RGB32);
    thumbnail.fill(Qt::red);
    timeline.setThumbnails(a.media.path,{thumbnail,thumbnail});
    timeline.setWaveform(a.media.path,{.1f,.5f,1.f,.3f,.5f,.4f});
    CHECK(!timeline.grab().isNull());
    timeline.setSnapping(false);
    timeline.setSelections({0,1});
    CHECK(timeline.selectedIndices().size() == 2);
    timeline.setSelection(1);
    QObject::connect(&timeline,&Timeline::editRequested,[&](const Project &next,int i,qint64 ms,const QString &){
        p = next;
        timeline.setProject(p);
        timeline.setSelection(i);
        timeline.setPosition(ms);
    });
    auto key = [&](int k) {
        QKeyEvent e(QEvent::KeyPress,k,Qt::NoModifier);
        QApplication::sendEvent(&timeline,&e);
    };
    timeline.setPosition(1000);
    key(Qt::Key_M);
    CHECK(p.markers == QVector<qint64>{1000});
    key(Qt::Key_I);
    timeline.setPosition(3000);
    key(Qt::Key_O);
    key(Qt::Key_L);
    CHECK(p.rangeIn == 1000 && p.rangeOut == 3000 && p.loop);
    auto drag = [&](QPoint a, QPoint b) {
        auto mouse = [&](QEvent::Type type,QPoint point,Qt::MouseButton button,Qt::MouseButtons buttons) {
            QMouseEvent event(type,QPointF(point),QPointF(timeline.mapToGlobal(point)),button,buttons,Qt::NoModifier);
            QApplication::sendEvent(&timeline,&event);
        };
        mouse(QEvent::MouseButtonPress,a,Qt::LeftButton,Qt::LeftButton);
        mouse(QEvent::MouseMove,b,Qt::NoButton,Qt::LeftButton);
        mouse(QEvent::MouseButtonRelease,b,Qt::LeftButton,Qt::NoButton);
    };
    // At 100% zoom, 64 px are exactly 1 second. V2 spans y=176..231.
    drag({310,200},{374,200});
    CHECK(p.clips[1].startMs == 2000 && p.clips[0].outMs == 8000);
    CHECK(p.clips[1].transition == "slideleft");
    drag({312,200},{376,200});
    CHECK(p.clips[1].inMs == 1000 && p.clips[1].startMs == 3000);
    drag({430,200},{430,145});
    CHECK(p.clips[1].track == 2);
    p.tracks[2].locked = true;
    timeline.setProject(p);
    drag({430,145},{494,145});
    CHECK(p.clips[1].startMs == 3000);
    p.tracks[2].locked = false;
    Clip text;
    text.media = Media{"",604800000,0,0,false,MediaKind::Text};
    text.caption = "字幕";
    text.track = 3;
    text.startMs = 2000;
    text.outMs = 3000;
    p.clips.append(text);
    timeline.setProject(p);
    drag({312,90},{248,90});
    CHECK(p.clips[2].startMs == 1000 && p.clips[2].duration() == 4000);
    drag({220,90},{465,157});
    CHECK(timeline.selectedIndices().size() == 2);
    drag({430,145},{494,145});
    CHECK(timeline.selectedIndices().size() == 2);
    for (int i : timeline.selectedIndices())
        CHECK(p.clips[i].startMs == (p.clips[i].isText() ? 2000 : 4000));
    int dropTrack = -1;
    qint64 dropTime = -1;
    QObject::connect(&timeline,&Timeline::filesDroppedAt,[&](QStringList,int track,qint64 time){
        dropTrack = track;
        dropTime = time;
    });
    QTemporaryFile temp;
    CHECK(temp.open());
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(temp.fileName())});
    QDragEnterEvent enter({310,200},Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(&timeline,&enter);
    QDropEvent drop(QPointF(310,200),Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(&timeline,&drop);
    CHECK(dropTrack == 1 && dropTime == 2000);
    p.clips[0].outMs = p.clips[0].media.durationMs = 3600000;
    timeline.setProject(p);
    timeline.fit();
    for (auto *bar : timeline.findChildren<QScrollBar *>())
        if (bar->orientation() == Qt::Horizontal) CHECK(bar->maximum() <= 1);

    Project edits;
    a.outMs = 5000;
    b.startMs = 4000; b.outMs = 4000;
    text.startMs = 5000;
    Clip second=a; second.id="second"; second.inMs=5000; second.outMs=10000;
    a.id="first"; b.id="overlay"; text.id="dialogue";
    edits.clips = {a,second,b,text};
    edits.markers = {500,6000};
    Project shortCut = edits;
    CHECK(shortCut.split(33,0));
    CHECK(shortCut.clips[0].duration()==33);
    CHECK(shortCut.clips[0].id!=shortCut.clips[1].id);
    Project ripple = edits;
    CHECK(EditOps::eraseRange(ripple,0,5000));
    CHECK(ripple.mainDuration()==5000 && ripple.clips.size()==3);
    CHECK(ripple.clips[1].inMs==1000 && ripple.clips[1].startMs==0 && ripple.clips[1].duration()==3000);
    CHECK(ripple.clips[2].startMs==0);
    CHECK(ripple.markers==QVector<qint64>{1000});
    ripple=edits;
    ripple.tracks[1].locked=true;
    CHECK(EditOps::eraseRange(ripple,1000,3500));
    CHECK(ripple.mainDuration()==7500 && ripple.clips[3].startMs==4000);
    CHECK(ripple.clips[4].startMs==2500);

    // A cut through a reversed overlay preserves the correct source frames.
    Project insert=edits;
    insert.ripple=true;
    insert.clips[2].reverse=true;
    insert.tracks[3].ripple=false;
    Clip extra;
    extra.media=a.media; extra.inMs=500; extra.outMs=1500;
    const int placed=EditOps::place(insert,extra,5000);
    CHECK(placed>=0 && insert.startOf(placed)==5000);
    CHECK(insert.mainDuration()==11000 && insert.clips.size()==6);
    CHECK(insert.clips[3].startMs==4000 && insert.clips[3].inMs==3000 && insert.clips[3].outMs==4000);
    CHECK(insert.clips[4].startMs==6000 && insert.clips[4].inMs==0 && insert.clips[4].outMs==3000);
    CHECK(insert.clips[5].startMs==5000 && insert.markers.last()==7000);
    CHECK(insert.clips[3].id!=insert.clips[4].id);

    auto old=edits;
    old.ripple=true;
    const auto contents=EditOps::extract(old,{0});
    CHECK(contents.size()==2 && contents.at(1).id=="overlay");
    CHECK(contents.at(1).startMs==4000 && contents.at(1).duration()==1000);
    auto restored=old;
    CHECK(EditOps::eraseRange(restored,0,5000));
    CHECK(EditOps::paste(restored,contents,0)>=0);
    CHECK(restored.mainDuration()==old.mainDuration());
    CHECK(restored.clips.at(1).startMs==4000 && restored.clips.at(1).duration()==1000);
    CHECK(restored.clips.last().startMs==5000);
    Project intervals=edits;
    auto third=second;
    third.id="third"; intervals.clips.insert(2,third);
    intervals.clips[4].startMs=11000;
    const auto copies=EditOps::extract(intervals,{0,2,4});
    CHECK(copies.size()==3 && copies.last().startMs==6000);

    auto trimmed=old;
    CHECK(trimmed.trim(0,1000,3500));
    CHECK(EditOps::followTrim(old,trimmed,0)==0);
    CHECK(trimmed.mainDuration()==7500);
    CHECK(trimmed.clips[2].inMs==1000 && trimmed.clips[2].startMs==2500);
    CHECK(trimmed.clips[3].startMs==2500 && trimmed.markers==QVector<qint64>{3500});

    // I/O, like markers, follows the footage when the first clip is retimed.
    old.rangeIn=1000; old.rangeOut=6000;
    auto constant=old;
    constant.clips[0].setSpeed(2);
    EditOps::remapFollowers(old,constant);
    CHECK(constant.clips[2].startMs==2000 && constant.clips[3].startMs==2500);
    CHECK(constant.markers==QVector<qint64>({250,3500}));
    CHECK(constant.rangeIn==500 && constant.rangeOut==3500);

    // Reverse playback starts at the high end of the source. The 4 s clip
    // occupies [5,7) before retiming, then 500 ms at 4x and 2 s at 1x.
    auto curve=old;
    curve.clips[1].reverse=true;
    curve.clips[1].inMs=6000;
    curve.clips[1].setSpeed(2);
    curve.clips[2].startMs=6250;
    curve.clips[3].startMs=7500;
    Clip fixed=b; fixed.track=2; fixed.id="fixed"; fixed.startMs=6250;
    Clip independent=text; independent.track=4; independent.id="independent"; independent.startMs=7500;
    curve.clips << fixed << independent;
    curve.tracks[2].locked=true;
    curve.tracks[4].ripple=false;
    curve.markers={1000,5500,6000,6500,7000,7300};
    curve.rangeIn=5500; curve.rangeOut=6500;
    auto result=curve;
    CHECK(result.split(6000,1));
    result.clips[1].setSpeed(4);
    result.clips[2].setSpeed(1);
    auto disabled=result;
    EditOps::remapSpeedCurve(curve,result,1);
    CHECK(result.mainDuration()==7500);
    CHECK(result.clips[3].startMs==6000 && result.clips[3].duration()==4000);
    CHECK(result.clips[4].startMs==8000 && result.clips[4].duration()==3000);
    CHECK(result.clips[5].startMs==6250 && result.clips[6].startMs==7500);
    CHECK(result.markers==QVector<qint64>({1000,5250,5500,6500,7500,7800}));
    CHECK(result.rangeIn==5250 && result.rangeOut==6500);
    disabled.ripple=curve.ripple=false;
    EditOps::remapSpeedCurve(curve,disabled,1);
    CHECK(disabled.clips[3].startMs==6250 && disabled.clips[4].startMs==7500);
    CHECK(disabled.markers==curve.markers && disabled.rangeIn==5500 && disabled.rangeOut==6500);

    Project custom;
    const int v4=custom.addTrack(0,"插图"), a5=custom.addTrack(2,"第二人声");
    extra.track=v4;
    CHECK(EditOps::place(custom,extra,500)==0 && !custom.clips.at(0).isAudio());
    extra.id=EditOps::newId();
    extra.track=a5;
    CHECK(EditOps::place(custom,extra,0)==1 && custom.clips.at(1).isAudio());

    edits.clips[0].groupId = edits.clips[2].groupId = "g";
    edits.clips[2].linkId = edits.clips[3].linkId = "l";
    timeline.setProject(edits);
    timeline.setSelection(0);
    CHECK(timeline.selectedIndices()==QVector<int>({0,2,3}));
    timeline.setZoom(100);
    edits.clips[2].keys={{1000,0,0,1.5,0,1,1}};
    timeline.setProject(edits);
    drag({502,223},{566,223});
    CHECK(p.clips[2].keys.size()==1 && p.clips[2].keys[0].ms==2000);
    return 0;
}
