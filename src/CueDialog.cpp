#include "CueReview.h"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>

namespace CueReview {
bool review(QWidget *parent,Project &next,QString &error) {
    error.clear();
    QDialog dialog(parent);
    dialog.setWindowTitle("字幕检查、纠错词典与逐字高亮");
    dialog.resize(900,660);
    auto layout=new QVBoxLayout(&dialog);
    auto settings=new QHBoxLayout;
    auto tracks=new QComboBox;
    for (int i=0;i<next.tracks.size();++i) if (next.trackKind(i)==1)
        tracks->addItem(next.tracks.at(i).name,i);
    settings->addWidget(tracks,1);
    auto value=[&](QString label,int max,int initial){
        settings->addWidget(new QLabel(label));
        auto spin=new QSpinBox;
        spin->setRange(2,max);spin->setValue(initial);
        settings->addWidget(spin);
        return spin;
    };
    auto length=value("每句字数上限",500,22),speed=value("每秒字数上限",100,12),minimum=value("最短毫秒",60000,500);
    layout->addLayout(settings);
    auto dict=new QPlainTextEdit;
    dict->setPlaceholderText("每行填写一组纠错词，例如  剪集=剪辑\n优先匹配长词，修正结果不再重复替换。");
    dict->setMaximumHeight(84);
    dict->setPlainText(QSettings().value("subtitles/corrections").toString());
    layout->addWidget(dict);
    auto options=new QHBoxLayout;
    auto style=new QComboBox;
    style->addItems({"保留当前高亮","启用逐字高亮（替换打字机动画）","关闭逐字高亮"});
    auto refresh=new QPushButton("检查字幕并预览纠错");
    auto select=new QPushButton("全选"),clear=new QPushButton("全不选");
    options->addWidget(style);options->addStretch();
    for (auto b:{select,clear,refresh}) options->addWidget(b);
    layout->addLayout(options);
    auto table=new QTableWidget(0,4);
    table->setHorizontalHeaderLabels({"起点","检查结果","原字幕","词典修正"});
    table->horizontalHeader()->setSectionResizeMode(0,QHeaderView::ResizeToContents);
    for (int i=1;i<4;++i) table->horizontalHeader()->setSectionResizeMode(i,QHeaderView::Stretch);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(table,1);
    auto status=new QLabel;
    status->setWordWrap(true);
    layout->addWidget(status);
    auto buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto ok=buttons->addButton("应用勾选项并保存词典",QDialogButtonBox::AcceptRole);
    layout->addWidget(buttons);
    QVector<Report> reports;
    auto analyze=[&]{
        table->setRowCount(0);ok->setEnabled(false);
        QMap<QString,QString> terms;
        for (const auto &line:dict->toPlainText().split('\n',Qt::SkipEmptyParts)) {
            if (line.trimmed().isEmpty()) continue;
            const auto eq=line.indexOf('=');
            const auto word=line.left(eq).trimmed();
            if (eq<=0 || word.isEmpty() || terms.contains(word)) {
                status->setText("请按“原词=新词”填写，每个原词只能出现一次。");return;
            }
            terms[word]=line.mid(eq+1).trimmed();
        }
        Dictionary dictionary;
        QString reason;
        if (!dictionary.load(terms,reason)) {status->setText(reason);return;}
        const auto track=tracks->currentData().toInt();
        reports=inspect(next,track,{length->value(),minimum->value(),double(speed->value())},dictionary,reason);
        if (!reason.isEmpty()) {status->setText(reason);return;}
        const QMap<QString,QString> types{{"dictionary","可修正"},{"overlap","重叠"},{"short","时长短"},
             {"fast","过快"},{"long","过长"},{"duplicate","相邻重复"},{"whitespace","首尾空白"},{"invalidTiming","字级时间异常"}};
        int flagged=0;
        table->setRowCount(int(reports.size()));
        for (int i=0;i<reports.size();++i) {
            const auto &r=reports.at(i);
            const auto &c=next.clips.at(r.index);
            auto tick=new QTableWidgetItem(timeCode(c.startMs));
            tick->setCheckState(r.corrected!=c.caption?Qt::Checked:Qt::Unchecked);
            table->setItem(i,0,tick);
            QStringList kinds;
            for (const auto &k:r.issues) kinds<<types.value(k);
            if (!kinds.isEmpty()) ++flagged;
            const QStringList values{kinds.join("、"),c.caption,r.corrected};
            for (int j=0;j<3;++j) {
                auto item=new QTableWidgetItem(values.at(j));
                item->setToolTip(values.at(j));
                table->setItem(i,j+1,item);
            }
        }
        ok->setEnabled(!next.tracks.at(track).locked);
        status->setText(ok->isEnabled()?QString("共 %1 句，%2 句需检查。只对勾选句应用词典和高亮。改字后逐字时间将按句长估算，其他提示需手动处理。")
                        .arg(reports.size()).arg(flagged):"此轨已锁定，仅可检查。");
    };
    auto invalidate=[&]{ok->setEnabled(false);status->setText("检查条件已变化，请重新检查字幕。");};
    QObject::connect(refresh,&QPushButton::clicked,&dialog,analyze);
    QObject::connect(dict,&QPlainTextEdit::textChanged,&dialog,invalidate);
    QObject::connect(tracks,&QComboBox::currentIndexChanged,&dialog,analyze);
    for (auto b:{length,minimum,speed}) QObject::connect(b,&QSpinBox::valueChanged,&dialog,invalidate);
    for (auto b:{select,clear}) QObject::connect(b,&QPushButton::clicked,&dialog,[&,b]{
        for (int i=0;i<table->rowCount();++i) table->item(i,0)->setCheckState(b==select?Qt::Checked:Qt::Unchecked);
    });
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    analyze();
    if (dialog.exec()!=QDialog::Accepted || !ok->isEnabled()) return false;
    QSettings().setValue("subtitles/corrections",dict->toPlainText());
    bool changed=false;
    for (int i=0;i<reports.size();++i) {
        if (table->item(i,0)->checkState()!=Qt::Checked) continue;
        const auto &r=reports.at(i);
        auto &c=next.clips[r.index];
        if (r.corrected!=c.caption) {setText(c,r.corrected);changed=true;}
        if (style->currentIndex()) {
            const bool on=style->currentIndex()==1;
            if (on && c.animation=="typewriter") {c.animation.clear();changed=true;}
            if (c.highlight!=on) {c.highlight=on;changed=true;}
        }
    }
    return changed;
}
}
