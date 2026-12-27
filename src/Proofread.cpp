#include "Editor.h"
#include "Preview.h"
#include "SubtitleTools.h"
#include <QDoubleSpinBox>
#include <QSpinBox>

#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>
#include <utility>

void Editor::proofread() {
    if (importing || project.tracks[3].locked)
        return notice("请先完成导入并解锁字幕轨");

    struct Cue { int index; Clip clip; QString text; };
    QVector<Cue> rows;
    for (int i = 0; i < project.clips.size(); ++i) {
        const auto &c = project.clips.at(i);
        if (c.track == 3 && c.isText() && !(c.fx.value("adjustment").toBool() || c.fx.contains("shape")))
            rows.append(Cue{i, c, c.caption});
    }
    if (rows.isEmpty()) return notice("请先添加、导入或自动识别 T1 字幕");
    std::stable_sort(rows.begin(), rows.end(), [this](const Cue &a, const Cue &b) {
        return project.clips.at(a.index).startMs < project.clips.at(b.index).startMs;
    });

    preview->pause();
    QDialog dialog(this);
    dialog.setWindowTitle("校对字幕 · T1");
    dialog.resize(780, 540);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(18, 18, 18, 18);
    layout->setSpacing(10);
    auto *tools = new QHBoxLayout;
    auto *query = new QLineEdit;
    query->setObjectName("cueQuery");
    query->setPlaceholderText("查找文字，区分大小写");
    auto *replacement = new QLineEdit;
    replacement->setObjectName("cueReplacement");
    replacement->setPlaceholderText("替换为");
    auto *find = new QPushButton("下一条");
    auto *replace = new QPushButton("全部替换");
    replace->setObjectName("replaceAll");
    for (auto *b : {find, replace}) b->setAutoDefault(false);
    tools->addWidget(query, 1);
    tools->addWidget(replacement, 1);
    tools->addWidget(find);
    tools->addWidget(replace);
    layout->addLayout(tools);
    auto *list = new QListWidget;
    list->setObjectName("cueList");
    list->setUniformItemSizes(true);
    list->setTextElideMode(Qt::ElideRight);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(list, 1);
    auto *edit = new QPlainTextEdit;
    edit->setObjectName("cueEditor");
    edit->setMaximumHeight(100);
    layout->addWidget(edit);
    auto *bottom = new QHBoxLayout;
    auto *status = new QLabel;
    status->setObjectName("muted");
    bottom->addWidget(status, 1);
    auto *buttons = new QDialogButtonBox;
    buttons->addButton("取消", QDialogButtonBox::RejectRole);
    auto *apply = buttons->addButton("应用", QDialogButtonBox::AcceptRole);
    apply->setObjectName("accent");
    apply->setAutoDefault(false);
    bottom->addWidget(buttons);
    layout->addLayout(bottom);

    auto *clock=new QHBoxLayout;
    auto timeBox=[&](const QString &name) {
        auto *box=new QDoubleSpinBox;
        box->setDecimals(3); box->setSingleStep(.04);
        box->setRange(0,315964800); box->setSuffix(" 秒"); box->setKeyboardTracking(false);
        box->setObjectName(name);
        clock->addWidget(box);
        return box;
    };
    clock->addWidget(new QLabel("起点"));
    auto *begin=timeBox("cueStart");
    clock->addWidget(new QLabel("终点"));
    auto *end=timeBox("cueEnd");
    auto *listen=new QPushButton("试听本句");
    auto *split=new QPushButton("光标处分句");
    auto *merge=new QPushButton("合并下句");
    for(auto *b:{listen,split,merge}) {clock->addWidget(b); b->setAutoDefault(false);}
    layout->insertLayout(3,clock);
    auto *commands=new QHBoxLayout;
    auto *limit=new QSpinBox;
    limit->setRange(5,120); limit->setValue(22); limit->setSuffix(" 字");
    auto *divide=new QPushButton("按标点和长度断句");
    auto *conflict=new QPushButton("下一处异常");
    commands->addWidget(limit); commands->addWidget(divide); commands->addWidget(conflict);
    commands->addStretch();
    layout->insertLayout(4,commands);
    auto *player=new Preview(&dialog);
    player->setMaximumHeight(150);
    player->hide();
    layout->insertWidget(1,player);
    const int originalSize=int(rows.size());
    auto changed=[&](const Cue &cue) {
        if(cue.index<0) return true;
        const auto &old=project.clips.at(cue.index);
        return cue.text!=old.caption || cue.clip.startMs!=old.startMs || cue.clip.duration()!=old.duration();
    };
    auto warning=[&](int i) {
        const auto &c=rows.at(i).clip;
        return c.duration()<300 || (i>0 && rows.at(i-1).clip.startMs+rows.at(i-1).clip.duration()>c.startMs);
    };
    auto updateRow = [&](int row) {
        const auto &cue=rows.at(row);
        const auto &c=cue.clip;
        auto time=timeCode(c.startMs)+" – "+timeCode(c.startMs+c.duration());
        list->item(row)->setText((warning(row)?"⚠  ":"")+time+(changed(cue)?"    ●  ":"        ")+cue.text.simplified().left(160));
    };
    auto reload = [&] {
        const int row = list->currentRow();
        if (row < 0) return;
        player->pause();player->hide();
        const QSignalBlocker block(edit), blockA(begin), blockB(end);
        const auto &c=rows.at(row).clip;
        begin->setValue(c.startMs/1000.);
        end->setValue((c.startMs+c.duration())/1000.);
        edit->setPlainText(rows.at(row).text);
        merge->setEnabled(row+1<rows.size());
    };
    auto validate = [&] {
        const auto needle = query->text();
        int changedCount = 0, matched = 0, invalid = -1, issues=0;
        for (int i = 0; i < rows.size(); ++i) {
            const auto &cue = rows.at(i);
            if (changed(cue)) ++changedCount;
            if(warning(i)) ++issues;
            if(cue.clip.outMs<=cue.clip.inMs || cue.clip.outMs>604800000 || cue.clip.startMs>315360000000LL) invalid=i;
            if (!needle.isEmpty() && cue.text.contains(needle)) ++matched;
            if (invalid < 0 && (cue.text.size() > 16384 || cue.text.trimmed().isEmpty())) invalid = i;
        }
        find->setEnabled(matched > 0);
        replace->setEnabled(matched > 0 && needle != replacement->text());
        apply->setEnabled((changedCount>0 || originalSize!=rows.size()) && invalid<0);
        conflict->setEnabled(issues>0);
        status->setText(invalid >= 0 ? QString("第 %1 条时间或内容无效").arg(invalid + 1)
            : QString("共 %1 条 · 匹配 %2 · 修改 %3 · 重叠或过短 %4").arg(rows.size()).arg(matched).arg(changedCount).arg(issues));
    };

    auto reloadList=[&](int index) {
        const QSignalBlocker blocker(list);
        list->clear();
        for(int i=0;i<rows.size();++i) { list->addItem(QString{}); updateRow(i); }
        list->setCurrentRow(index);
        reload();validate();
    };
    auto setTimes=[&] {
        const int i=list->currentRow(); if(i<0) return;
        auto &c=rows[i].clip;
        c.startMs=qRound64(begin->value()*1000.);
        c.inMs=0; c.speed=1; c.outMs=qRound64(end->value()*1000.)-c.startMs;
        updateRow(i); if(i+1<rows.size()) updateRow(i+1); validate();
    };
    connect(begin,&QDoubleSpinBox::valueChanged,&dialog,setTimes);
    connect(end,&QDoubleSpinBox::valueChanged,&dialog,setTimes);
    connect(conflict,&QPushButton::clicked,&dialog,[&] {
        for(int i=1;i<=rows.size();++i) {
            int pos=int((i+list->currentRow())%rows.size());
            if(warning(pos)) {list->setCurrentRow(pos);return;}
        }
    });
    qint64 stopAt=0;
    connect(player,&Preview::positionChanged,&dialog,[&](qint64 t){ if(t>=stopAt) player->pause(); });
    connect(listen,&QPushButton::clicked,&dialog,[&] {
        if(player->isPlaying()) {player->pause();return;}
        const auto &cue=rows.at(list->currentRow());
        auto sample=project;
        sample.loop=false;
        sample.clips.removeIf([](const Clip &c){return c.track==3 && !(c.fx.value("adjustment").toBool() || c.fx.contains("shape"));});
        auto c=cue.clip; c.caption=cue.text;
        if(c.outMs<=c.inMs) return;
        sample.clips<<c;
        stopAt=c.startMs+c.duration();
        player->show(); player->setProject(sample,c.startMs,4); player->togglePlayback();
    });
    auto divideAt=[&](int row,const QVector<int> &cuts) {
        auto src=rows.at(row);
        if(src.clip.caption!=src.text) src.clip.fx.remove("glyphMs");
        src.clip.caption=src.text;
        auto parts=splitCaption(src.clip,cuts);
        if(parts.size()<2) return;
        rows.removeAt(row);
        for(int i=0;i<parts.size();++i) rows.insert(row+i,Cue{i?-1:src.index,parts[i],parts[i].caption});
    };
    connect(split,&QPushButton::clicked,&dialog,[&] {
        const int i=list->currentRow();
        divideAt(i,{edit->textCursor().position()});reloadList(i);
    });
    connect(divide,&QPushButton::clicked,&dialog,[&] {
        for(int i=int(rows.size())-1;i>=0;--i) divideAt(i,captionBreaks(rows.at(i).text,limit->value()));
        reloadList(0);
    });
    connect(merge,&QPushButton::clicked,&dialog,[&] {
        int i=list->currentRow();
        if(i<0 || i+1>=rows.size()) return;
        auto other=rows.takeAt(i+1);
        auto &dst=rows[i];
        dst.text+="\n"+other.text;
        const auto duration=qMax(dst.clip.duration(),other.clip.startMs+other.clip.duration()-dst.clip.startMs);
        dst.clip.speed=1; dst.clip.inMs=0; dst.clip.outMs=duration;
        reloadList(i);
    });
    int initial = 0;
    for (int i = 0; i < rows.size(); ++i) {
        if (rows.at(i).index == selected) initial = i;
        list->addItem(QString{});
        updateRow(i);
    }
    connect(list, &QListWidget::currentRowChanged, &dialog, reload);
    connect(edit, &QPlainTextEdit::textChanged, &dialog, [&] {
        const int row = list->currentRow();
        if (row < 0) return;
        rows[row].text = edit->toPlainText();
        updateRow(row);
        validate();
    });
    connect(query, &QLineEdit::textChanged, &dialog, validate);
    connect(replacement, &QLineEdit::textChanged, &dialog, validate);
    connect(query, &QLineEdit::returnPressed, find, &QPushButton::click);
    connect(find, &QPushButton::clicked, &dialog, [&] {
        const int current = list->currentRow();
        for (int n = 1; n <= rows.size(); ++n) {
            const int row = int((current + n) % rows.size());
            if (!rows.at(row).text.contains(query->text())) continue;
            list->setCurrentRow(row);
            edit->moveCursor(QTextCursor::Start);
            edit->find(query->text(), QTextDocument::FindCaseSensitively);
            break;
        }
    });
    connect(replace, &QPushButton::clicked, &dialog, [&] {
        const auto before = query->text(), after = replacement->text();
        if (before.isEmpty() || before == after) return;
        // Validate the entire replacement before updating any row.
        auto revised = rows;
        qint64 total = 0;
        for (int i = 0; i < revised.size(); ++i) {
            auto &value = revised[i].text;
            if (after.size() > before.size()) {
                qsizetype size = value.size();
                for (qsizetype pos = 0; (pos = value.indexOf(before, pos)) >= 0; pos += before.size()) {
                    size += after.size() - before.size();
                    if (size > 16384) {
                        status->setText(QString("第 %1 条替换后过长，未替换").arg(i + 1));
                        return;
                    }
                }
            }
            value.replace(before, after);
            total += value.size();
            if (value.trimmed().isEmpty() || total > 64 * 1024 * 1024) {
                status->setText(QString("第 %1 条为空或总长度过大，未替换").arg(i + 1));
                return;
            }
        }
        rows.swap(revised);
        for (int i = 0; i < rows.size(); ++i)
            if (rows.at(i).text != revised.at(i).text) updateRow(i);
        reload();
        validate();
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    list->setCurrentRow(initial);
    validate();
    if (dialog.exec() != QDialog::Accepted || !apply->isEnabled()) return;

    Project next = project;
    auto &clips=next.clips;
    clips.removeIf([](const Clip &c){return c.track==3 && c.isText() && !(c.fx.value("adjustment").toBool() || c.fx.contains("shape"));});
    const int index=int(clips.size())+qMax(0,list->currentRow());
    for(const auto &cue : std::as_const(rows)) {
        auto c=cue.clip;
        if(changed(cue)) c.fx.remove("asr");
        if(c.caption!=cue.text || (cue.index>=0 && c.duration()!=project.clips.at(cue.index).duration()))
            c.fx.remove("glyphMs");
        c.caption=cue.text.trimmed();
        clips.append(c);
    }
    change(next,index,clips.at(index).startMs,"已应用字幕校对");
}
