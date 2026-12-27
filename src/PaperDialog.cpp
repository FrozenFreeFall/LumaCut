#include <QFileInfo>
#include "PaperEdit.h"
#include "AVTools.h"
#include "Editor.h"
#include "Preview.h"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QVBoxLayout>

namespace {
using namespace PaperEdit;
class PaperDialog final:public QDialog {
    const Project &source;
    int selected;
    Preview *player;
    QLabel *summary,*timing;
    QPushButton *applyButton;
    QListWidget *cues,*review;
    QPlainTextEdit *text;
    QLineEdit *words;
    QComboBox *audio,*lane;
    QSpinBox *minimum,*threshold,*padding;
    Cuts suggestions;
    qint64 playEnd=-1;
    int row() const {
        return cues->currentItem()?cues->currentItem()->data(Qt::UserRole).toInt():-1;
    }
    Cuts chosen() const {
        Cuts result;
        for (int i=0;i<review->count();++i)
            if (review->item(i)->checkState()==Qt::Checked) result<<suggestions.at(i);
        return result;
    }
    void updateCount() {
        const auto cuts=merge(chosen());
        applyButton->setEnabled(!cuts.isEmpty());
        summary->setText(tr("已选 %1 个区间，共删 %2。锁定轨和关闭波纹跟随的副轨保持原位。")
                         .arg(cuts.size()).arg(timeCode(total(cuts))));
    }
    void add(Cuts candidates) {
        if (candidates.isEmpty()) {
            summary->setText(tr("没有找到符合条件的候选。"));
            return;
        }
        const int first=review->count();
        {
            QSignalBlocker blocker(review);
            QSet<QPair<qint64,qint64>> seen;
            for (int i=0;i<suggestions.size();++i) {
                const auto &s=suggestions.at(i);
                seen.insert({s.start,s.end});
            }
            for (const auto &c:std::as_const(candidates)) {
                if (seen.contains({c.start,c.end})) continue;
                seen.insert({c.start,c.end});
                suggestions<<c;
                const auto kind=c.reason=="silence"?tr("停顿"):c.reason=="filler"?tr("口头禅"):tr("选段");
                auto item=new QListWidgetItem(QString("%1 – %2  %3%4  %5")
                   .arg(timeCode(c.start),timeCode(c.end),kind,c.estimated?tr(" · 估算"):"",c.text.simplified()),review);
                item->setCheckState(Qt::Checked);
            }
        }
        if (review->count()>first) review->setCurrentRow(first);
        updateCount();
    }
    void cueList() {
        cues->clear();
        text->clear();
        timing->setText(tr("此轨没有文字稿。请先导入字幕或使用语音识别。"));
        for (const auto &r:source.subtitleRows(lane->currentData().toInt())) {
            const auto &c=source.clips.at(r.second);
            if (!isCue(c)) continue;
            auto item=new QListWidgetItem(timeCode(r.first)+"  "+c.caption.simplified(),cues);
            item->setData(Qt::UserRole,r.second);
            if (r.second==selected) cues->setCurrentItem(item);
        }
        if (row()<0 && cues->count()) cues->setCurrentRow(0);
    }
    void playAt(const Project &p,qint64 start,qint64 end,bool play) {
        player->pause();
        playEnd=qMin(end,p.duration());
        player->setProject(p,start,2);
        if (play && playEnd>start) player->togglePlayback();
    }
    void findSilence() {
        if (audio->currentIndex()<0) return;
        if (padding->value()*2>=minimum->value()) {
            summary->setText(tr("最短停顿须大于两端留白之和。"));return;
        }
        const auto i=audio->currentData().toInt();
        const auto &c=source.clips.at(i);
        if (source.tracks[c.track].locked || (c.track && !source.tracks[c.track].ripple)) {
            summary->setText(tr("请解锁音源轨并开启波纹跟随。"));return;
        }
        player->pause();
        QProgressDialog progress(tr("正在分析所选片段…"),tr("取消"),0,100,this);
        progress.setWindowModality(Qt::WindowModal);
        progress.setAutoReset(false);
        progress.show();
        QString error;
        AVAnalysis::Envelope data;
        if (!AVAnalysis::readEnvelope(c,data,error,false,[&](int percent){
            progress.setValue(percent);
            QApplication::processEvents();
            return !progress.wasCanceled();
        })) {summary->setText(error);return;}
        const auto start=source.startOf(i);
        Cuts cuts;
        for (auto t:data.pauses(threshold->value(),minimum->value(),padding->value()))
            cuts.append({start+t.first,start+qMin(t.second,c.duration()),{},{},"silence"});
        if (!cuts.isEmpty() && total(cuts)>=c.duration()-2*padding->value()-10) {
            summary->setText(tr("整段都低于阈值，已保留原片。请检查音流或降低阈值。"));return;
        }
        add(cuts);
    }
public:
    Project next;
    qint64 position=0;
    PaperDialog(Editor *parent,const Project &p,int index):QDialog(parent),source(p),selected(index) {
        setWindowTitle(tr("文稿剪辑与口播粗剪"));
        resize(1080,740);
        auto layout=new QVBoxLayout(this);
        auto split=new QSplitter(this);
        layout->addWidget(split,1);
        auto left=new QWidget(split),right=new QWidget(split);
        auto input=new QVBoxLayout(left),output=new QVBoxLayout(right);
        input->addWidget(new QLabel(tr("选中一句，再在下方选取要删除的字词。未选字时删除整句。")));
        lane=new QComboBox(this);
        audio=new QComboBox(this);
        for (int i=0;i<p.tracks.size();++i) if (p.trackKind(i)==1) {
            lane->addItem(p.tracks.at(i).name,i);
            if (index>=0 && index<p.clips.size() && p.clips.at(index).track==i) lane->setCurrentIndex(lane->count()-1);
        }
        input->addWidget(lane);
        cues=new QListWidget(this);
        input->addWidget(cues,1);
        timing=new QLabel(this);
        input->addWidget(timing);
        text=new QPlainTextEdit(this);
        text->setReadOnly(true);
        text->setMaximumHeight(86);
        input->addWidget(text);
        auto mark=new QPushButton(tr("将所选字词或整句加入删减列表"),this);
        input->addWidget(mark);
        auto row1=new QHBoxLayout;
        words=new QLineEdit(defaultFillers().join("，"),this);
        row1->addWidget(words);
        auto filler=new QPushButton(tr("查找口头禅"));
        row1->addWidget(filler);
        input->addLayout(row1);
        input->addWidget(new QLabel(tr("分析音源片段（按原始音量）")));
        for (int i=0;i<p.clips.size();++i) {
            const auto &c=p.clips.at(i);
            if (!c.media.hasAudio || c.freeze) continue;
            audio->addItem(QString("%1  %2  %3").arg(timeCode(p.startOf(i)),p.tracks.at(c.track).name,
                           QFileInfo(c.media.path).fileName()),i);
            if (i==index) audio->setCurrentIndex(audio->count()-1);
        }
        audio->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        input->addWidget(audio);
        auto row2=new QHBoxLayout;
        auto field=[&](QString title,int min,int max,int value,QString unit) {
            auto spin=new QSpinBox;
            spin->setRange(min,max);spin->setValue(value);spin->setSuffix(unit);
            row2->addWidget(new QLabel(title));row2->addWidget(spin);
            return spin;
        };
        minimum=field(tr("停顿"),60,60000,500," ms");
        threshold=field(tr("阈值"),-90,-6,-38," dB");
        padding=field(tr("各留"),0,10000,100," ms");
        input->addLayout(row2);
        auto silence=new QPushButton(tr("查找过长停顿"));
        silence->setEnabled(audio->count()>0);
        input->addWidget(silence);

        player=new Preview(this);
        player->setMinimumSize(360,206);
        output->addWidget(player,3);
        output->addWidget(new QLabel(tr("删减列表（取消勾选可保留该段）")));
        review=new QListWidget(this);
        output->addWidget(review,2);
        auto controls=new QHBoxLayout;
        auto original=new QPushButton(tr("播放原段"));
        auto preview=new QPushButton(tr("试听剪后衔接"));
        auto clear=new QPushButton(tr("清空列表"));
        for (auto b:{original,preview,clear}) controls->addWidget(b);
        output->addLayout(controls);
        split->setStretchFactor(0,1);split->setStretchFactor(1,1);
        summary=new QLabel(this);
        summary->setWordWrap(true);
        layout->addWidget(summary);
        auto buttons=new QDialogButtonBox(QDialogButtonBox::Cancel,this);
        applyButton=buttons->addButton(tr("应用勾选的删减"),QDialogButtonBox::AcceptRole);
        layout->addWidget(buttons);
        connect(player,&Preview::positionChanged,this,[this](qint64 t){
            if (playEnd>=0 && t>=playEnd && player->isPlaying()) {playEnd=-1;player->pause();}
        });
        connect(player,&Preview::errorOccurred,summary,&QLabel::setText);
        connect(lane,&QComboBox::currentIndexChanged,this,[this]{cueList();});
        connect(cues,&QListWidget::currentRowChanged,this,[this]{
            if (row()<0) return;
            const auto &c=source.clips.at(row());
            timing->setText(Transcript(c).timed?tr("逐字时间已就绪"):tr("字词时间按句长均分，请试听核对剪辑点。"));
            text->setPlainText(c.caption);
            playAt(source,c.startMs,c.startMs+c.duration(),false);
        });
        connect(cues,&QListWidget::itemDoubleClicked,this,[this]{
            if (row()<0) return;
            const auto &c=source.clips.at(row());
            playAt(source,c.startMs,c.startMs+c.duration(),true);
        });
        connect(mark,&QPushButton::clicked,this,[this]{
            if (row()<0) return;
            const auto &c=source.clips.at(row());
            const auto cursor=text->textCursor();
            Cut cut;
            if (!Transcript(c).select(c,cursor.hasSelection()?cursor.selectionStart():0,
                                      cursor.hasSelection()?cursor.selectionEnd():int(c.caption.size()),cut)) {
                summary->setText(tr("请选择完整字词。"));return;
            }
            add({cut});
        });
        connect(filler,&QPushButton::clicked,this,[this]{
            const auto terms=words->text().split(QRegularExpression("[,，、\\s]+"),Qt::SkipEmptyParts);
            Cuts cuts;
            for (int i=0;i<cues->count();++i)
                cuts+=fillers(source.clips.at(cues->item(i)->data(Qt::UserRole).toInt()),terms);
            add(cuts);
        });
        connect(silence,&QPushButton::clicked,this,[this]{findSilence();});
        connect(review,&QListWidget::itemChanged,this,[this]{updateCount();});
        connect(clear,&QPushButton::clicked,this,[this]{review->clear();suggestions.clear();updateCount();});
        connect(original,&QPushButton::clicked,this,[this]{
            if (review->currentRow()<0) return;
            const auto &cut=suggestions.at(review->currentRow());
            playAt(source,qMax<qint64>(0,cut.start-650),cut.end+650,true);
        });
        auto compute=[this]{
            const auto cuts=chosen();
            if (cuts.isEmpty()) {summary->setText(tr("请勾选需要删减的区间。"));return false;}
            next=source;
            QString error;
            if (!PaperEdit::apply(next,cuts,error)) {summary->setText(error);return false;}
            const auto spans=merge(cuts);
            const auto anchor=review->currentRow()>=0?suggestions.at(review->currentRow()).start:spans.first().start;
            position=anchor;
            for (const auto &r:spans) if (anchor>r.start) position-=qMin(r.end,anchor)-r.start;
            position=qMin(position,next.duration());
            summary->setText(tr("项目时长 %1 → %2，合计删减 %3 个区间。").arg(timeCode(source.duration()),
                             timeCode(next.duration())).arg(spans.size()));
            return true;
        };
        connect(preview,&QPushButton::clicked,this,[this,compute]{
            if (compute()) playAt(next,qMax<qint64>(0,position-1400),position+1400,true);
        });
        connect(buttons,&QDialogButtonBox::accepted,this,[this,compute]{if(compute()) accept();});
        connect(buttons,&QDialogButtonBox::rejected,this,&QDialog::reject);
        updateCount();
        cueList();
    }
};
}

void installPaperEdit(Editor *editor,QMenu *menu) {
    auto action=menu->addAction(QObject::tr("文稿剪辑与口播粗剪…"),editor,[editor]{
        if (editor->importing || editor->exporting) return editor->notice("请等待导入或导出结束。");
        if (editor->project.clips.isEmpty()) return editor->notice("请先添加音视频片段或字幕。");
        editor->preview->pause();
        const auto before=editor->project;
        PaperDialog dialog(editor,before,editor->selected);
        if (dialog.exec()!=QDialog::Accepted) return;
        editor->change(dialog.next,dialog.next.indexAt(dialog.position),dialog.position,"文稿剪辑");
    });
    action->setObjectName("paperEdit");
}
