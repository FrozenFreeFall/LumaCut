#include "PaperEdit.h"
#include "CueReview.h"
#include <QCoreApplication>
#include <QDebug>
#include <stdexcept>

namespace {
using namespace PaperEdit;
void check(bool ok,const char *what) {if(!ok) throw std::runtime_error(what);}
Clip text(QString sentence,qint64 start,qint64 length) {
    Clip c;
    c.media.kind=MediaKind::Text;
    c.track=3;c.startMs=start;c.outMs=length;c.caption=sentence;
    return c;
}
void exercises() {
    auto c=text("甲😀乙",200,1200);
    c.fx["glyphMs"]=QVariantList{0,140,640};
    const Transcript tx(c);
    check(tx.timed && tx.glyphs.size()==3,"emoji must be one glyph");
    Cut cut;
    check(!tx.select(c,1,2,cut) && !tx.select(c,2,3,cut),"surrogate split accepted");
    check(tx.select(c,1,3,cut) && cut.start==340 && cut.end==840 && !cut.estimated,"timestamp mapping");
    check(fillers(text("那个地方，嗯，那个。",0,2000),defaultFillers()).size()==2,"whole filler matching");
    Project p;
    p.markers={200,500,900,2200};p.rangeIn=330;p.rangeOut=2000;
    auto locked=text("不可移动",1800,300);
    locked.track=4;p.tracks[4].locked=true;
    p.clips={c,locked};
    QString error;
    const auto original=p;
    check(!PaperEdit::apply(p,{cut},error,[]{return true;}) && p.clips.first().caption==c.caption,
          "cancelled edit must be atomic");
    check(PaperEdit::apply(p,{cut,cut},error),"edit failed");
    const auto result=p.clips.first();
    check(result.caption=="甲乙" && result.startMs==200 && result.duration()==700,"overlap merged once");
    check(result.fx.value("glyphMs").toList().size()==2 && result.fx.value("glyphMs").toList().last().toInt()==140,
          "remaining glyph timing");
    check(p.clips.last().startMs==1800 && p.rangeIn==330 && p.rangeOut==1500 &&
          p.markers==QVector<qint64>{200,400,1700},"ripple marks, range or locked caption");
    check(!PaperEdit::apply(p,{cut},error),"stale edit accepted");
    p=original;
    p.tracks[3].ripple=false;
    check(!PaperEdit::apply(p,{cut},error),"disabled ripple was ignored");
    p=original;
    p.tracks[4].locked=false;
    const auto first=CueReview::translate(p,3,4,{{"甲😀乙","A smile B"}},error);
    check(first.size()==1 && first.first().created && p.clips.size()==3,"local translation");
    const auto again=CueReview::translate(p,3,4,{{"甲😀乙","A smile B"}},error);
    check(again.size()==1 && !again.first().created && again.first().target==first.first().target &&
          p.clips.size()==3,"translation repeated");
    CueReview::Dictionary dictionary;
    check(dictionary.load({{"Ａ","z"},{"ＡＢ","xy"},{"xy","ignored"}},error),"load dictionary");
    QString out;
    check(dictionary.replace("ＡＢＡ",out,error) && out=="xyz","longest match without cascading");
}
}

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {exercises();}
    catch(const std::exception &e) {qCritical()<<e.what();return 1;}
    return 0;
}
