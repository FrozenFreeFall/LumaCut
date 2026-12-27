#include "Editor.h"
#include "Cli.h"
#include "Preview.h"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <atomic>

namespace {
struct Task {
    std::atomic_bool cancel{false};
    std::atomic_int progress{0};
};
struct Finding {
    qint64 timeline,source;
    QString title,detail;
};
struct Report {
    QString error;
    QVector<Finding> rows;
    Project changed;
    bool edited=false;
};

// Only value copies and atomics cross threads. No callbacks into a potentially
// closed dialog or mutable editor project are retained by the worker.
Report analyze(Project project,int index,QJsonObject request,const QVector<qint64> &splits,
               const std::shared_ptr<Task> &task) {
    using namespace cli;
    Report result;
    try {
        Registry r;
        Context ctx;
        ctx.p=std::move(project);
        ctx.cancelled=[task]{return task->cancel.load();};
        ctx.progress=[task](int p,QString){task->progress.store(p);};
        ctx.planned=[](QString){return false;};
        const auto clip=ctx.p.clips.at(index);
        const auto start=ctx.p.startOf(index);
        if (!splits.isEmpty()) {
            if (splits.size()>1024) fail("TOO_LARGE","一次最多分割 1024 个位置");
            const auto &split=r.get("clip.split");
            for (int i=int(splits.size())-1;i>=0;--i) {
                if (ctx.cancelled()) fail("CANCELLED","已取消");
                task->progress=100*(int(splits.size())-1-i)/int(splits.size());
                split.handler(ctx,{{"action","clip.split"},{"id",clip.id},{"time",splits[i]}});
            }
            result.edited=true;
            result.changed=std::move(ctx.p);
            return result;
        }
        request["file"]=clip.media.path;request["start"]=clip.inMs;request["end"]=clip.outMs;
        r.validate(request);
        const auto action=request["action"].toString();
        const auto data=r.get(action).handler(ctx,request);
        auto push=[&](qint64 at,QString label,QString detail,bool boundary=false) {
            const qint64 delta=clip.reverse?clip.outMs-at-(boundary?0:1):at-clip.inMs;
            const auto local=qBound<qint64>(0,qRound64(delta/clip.speed),clip.duration()-1);
            result.rows.append({start+local,at,label,detail});
        };
        auto interval=[&](const QJsonObject &row) {
            return QString("%1 – %2").arg(timeCode(row["start"].toInteger()),timeCode(row["end"].toInteger()));
        };
        if (action=="media.scenes") {
            for (const auto &v:data["scenes"].toArray()) {
                const auto row=v.toObject();const auto t=row["start"].toInteger();
                if (t!=clip.inMs) push(t,"镜头切点",QString("变化分数 %1").arg(row["score"].toDouble(),0,'f',1),true);
            }
        } else if (action=="media.blurDetect") {
            for (const auto &v:data["intervals"].toArray()) {
                const auto row=v.toObject();
                push(row[clip.reverse?"end":"start"].toInteger(),"疑似模糊",
                     interval(row)+QString("    峰值 %1").arg(row["peak"].toDouble(),0,'f',1),true);
            }
        } else if (action=="media.highlights") {
            for (const auto &v:data["highlights"].toArray()) {
                const auto row=v.toObject();
                push(row["time"].toInteger(),"精彩候选",interval(row)+QString("    评分 %1").arg(row["score"].toDouble()));
            }
        } else if (action=="media.chapters") {
            for (const auto &v:data["chapters"].toArray()) {
                const auto row=v.toObject();
                push(row[clip.reverse?"end":"start"].toInteger(),row["title"].toString(),interval(row),true);
            }
        } else if (action=="media.ocr") {
            for (const auto &v:data["frames"].toArray()) {
                const auto frame=v.toObject();
                QStringList lines;
                for (const auto &line:frame["lines"].toArray()) lines<<line.toObject()["text"].toString();
                if (!lines.isEmpty()) push(frame["time"].toInteger(),"屏幕文字",lines.join("  ·  "));
            }
        } else {
            for (const auto &v:data["matches"].toArray()) {
                const auto row=v.toObject();
                QString label=row["text"].toString();
                if (action=="media.privacy") label=row["reason"]=="email"?"邮箱":row["reason"]=="keyword"?"指定关键词":"连续数字";
                auto pct=[&](const QString &key){return QString::number(row[key].toDouble()*100,'f',1)+"%";};
                push(row["time"].toInteger(),label,
                     QString("左 %1    上 %2    宽 %3    高 %4").arg(pct("x"),pct("y"),pct("width"),pct("height")));
            }
        }
        if (result.rows.size()>10000) fail("TOO_LARGE","结果超过一万项，请缩小采样范围");
        std::stable_sort(result.rows.begin(),result.rows.end(),[](const Finding &a,const Finding &b){return a.timeline<b.timeline;});
    } catch (const Error &e) {result.error=e.message;}
    catch (const std::exception &e) {result.error=QString::fromUtf8(e.what());}
    return result;
}
} // namespace

void installInsights(Editor *editor,QMenu *menu) {
    menu->addAction("智能素材分析…",editor,[editor] {
        const auto index=editor->selected;
        const auto project=editor->project;
        if (index<0 || index>=project.clips.size()) {editor->notice("请先选中一个视频片段");return;}
        const auto &clip=project.clips.at(index);
        if (clip.isImage() || clip.isAudio() || clip.isText() || clip.freeze) {editor->notice("请选择动态画面片段");return;}
        editor->preview->pause();
        const auto revision=editor->liveRevision;
        const auto position=editor->preview->position();
        const auto start=project.startOf(index);
        QDialog dlg(editor);dlg.setWindowTitle("智能素材分析");dlg.resize(790,500);
        auto root=new QVBoxLayout(&dlg);
        auto line=new QHBoxLayout;root->addLayout(line);
        auto mode=new QComboBox;
        mode->addItem("镜头切点","media.scenes");mode->addItem("精彩片段","media.highlights");
        mode->addItem("模糊检测","media.blurDetect");mode->addItem("章节","media.chapters");
        mode->addItem("屏幕文字","media.ocr");mode->addItem("文字检索","media.search");
        mode->addItem("隐私复核","media.privacy");line->addWidget(mode);
        auto option=new QLabel;line->addWidget(option);
        auto value=new QDoubleSpinBox;line->addWidget(value);
        auto text=new QLineEdit;line->addWidget(text,1);
        line->addStretch();
        auto launch=new QPushButton("开始分析");auto stop=new QPushButton("取消任务");
        line->addWidget(launch);line->addWidget(stop);
        auto note=new QLabel;note->setWordWrap(true);root->addWidget(note);
        auto table=new QTableWidget(0,4);
        table->setHorizontalHeaderLabels({"时间线","原素材","内容","详情"});
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::ExtendedSelection);table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->horizontalHeader()->setStretchLastSection(true);
        for (int i=0;i<3;++i) table->setColumnWidth(i,128);
        root->addWidget(table,1);
        auto progress=new QProgressBar;root->addWidget(progress);
        auto status=new QLabel("选择分析类型，双击结果可定位。");status->setWordWrap(true);
        status->setTextFormat(Qt::PlainText);root->addWidget(status);
        auto buttons=new QDialogButtonBox(QDialogButtonBox::Close);
        auto mark=buttons->addButton("添加时间线标记",QDialogButtonBox::ActionRole);
        auto split=buttons->addButton("在选中位置分割",QDialogButtonBox::ActionRole);root->addWidget(buttons);
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dlg,&QDialog::reject);
        auto task=std::make_shared<Task>();
        QFutureWatcher<Report> watcher;
        QTimer timer;
        auto active=[&](bool busy) {
            launch->setEnabled(!busy);stop->setEnabled(busy);
            mode->setEnabled(!busy);value->setEnabled(!busy);text->setEnabled(!busy);
            table->setEnabled(!busy);
            mark->setEnabled(!busy && table->rowCount());split->setEnabled(!busy && table->rowCount() && !project.tracks[clip.track].locked);
            progress->setVisible(busy);
        };
        auto configure=[&] {
            const int i=mode->currentIndex();
            option->setText(QStringList{"阈值","窗口秒数","阈值","最少秒数","采样帧数","采样帧数","采样帧数"}[i]);
            value->setDecimals(i<4?2:0);value->setRange(i>=4?1.:i==1?.25:.01,i>=4?32.:i==0?100.:600.);
            value->setValue(i>=4?8:i==0?10:i==1?5:i==2?8:30);
            text->setVisible(i>=5);text->setPlaceholderText(i==5?"检索词":"额外关键词（可选）");
            note->setText(i>=4?"使用本机 Windows OCR。坐标相对原画面左上角。采样可能漏检，隐私信息请逐帧复核。":
                "分析所选片段的原素材范围，结果已换算到工程时间线。按住 Ctrl 或 Shift 多选，确认后可标记或分割。");
            table->setRowCount(0);active(false);
        };
        configure();QObject::connect(mode,&QComboBox::currentIndexChanged,&dlg,configure);
        QObject::connect(&timer,&QTimer::timeout,&dlg,[&]{progress->setValue(task->progress);});
        QObject::connect(stop,&QPushButton::clicked,&dlg,[&]{task->cancel=true;stop->setEnabled(false);});
        auto run=[&](QJsonObject request,QVector<qint64> positions) {
            task->cancel=false;task->progress=0;progress->setValue(0);timer.start(120);active(true);
            status->setText(positions.isEmpty()?"正在分析…":"正在分割…");
            watcher.setFuture(QtConcurrent::run(analyze,project,index,request,positions,task));
        };
        QObject::connect(&watcher,&QFutureWatcher<Report>::finished,&dlg,[&] {
            timer.stop();
            auto result=watcher.result();
            active(false);
            if (task->cancel) {status->setText("已取消操作");return;}
            if (!result.error.isEmpty()) {status->setText(result.error);return;}
            if (revision!=editor->liveRevision) {status->setText("工程已更改，请重新打开分析窗口");return;}
            if (result.edited) {
                editor->change(std::move(result.changed),index,position,"按分析结果分割");dlg.accept();return;
            }
            table->setRowCount(result.rows.size());
            int i=0;
            for (const auto &row:result.rows) {
                int j=0;
                for (const auto &v:QStringList{timeCode(row.timeline),timeCode(row.source),row.title,row.detail}) {
                    auto item=new QTableWidgetItem(v);item->setData(Qt::UserRole,row.timeline);
                    item->setToolTip(v.toHtmlEscaped());table->setItem(i,j++,item);
                }
                ++i;
            }
            if (table->rowCount()) table->selectAll();
            active(false);
            status->setText(QString("找到 %1 项。请按需选择，分割会同步关联片段。").arg(result.rows.size()));
        });
        QObject::connect(launch,&QPushButton::clicked,&dlg,[&] {
            QJsonObject request{{"action",mode->currentData().toString()}};
            const int i=mode->currentIndex();
            if (i==0 || i==2) request["threshold"]=value->value();
            if (i==1 || i==3) request[i==1?"windowMs":"minDurationMs"]=qRound(value->value()*1000);
            if (i>=4) request["count"]=int(value->value());
            if (i==5) request["query"]=text->text();
            if (i==6 && !text->text().isEmpty()) request["keyword"]=text->text();
            table->setRowCount(0);run(request,{});
        });
        auto selected=[&] {
            QVector<qint64> times;
            for (const auto index:table->selectionModel()->selectedRows()) times<<index.data(Qt::UserRole).toLongLong();
            std::sort(times.begin(),times.end());times.erase(std::unique(times.begin(),times.end()),times.end());
            if (revision!=editor->liveRevision) {times.clear();status->setText("工程已更改，请重新打开分析窗口");}
            else if (times.isEmpty()) status->setText("请先选择结果");
            return times;
        };
        QObject::connect(mark,&QPushButton::clicked,&dlg,[&] {
            const auto times=selected();
            if (times.isEmpty()) return;
            auto next=project;
            next.markers+=times;
            std::sort(next.markers.begin(),next.markers.end());
            next.markers.erase(std::unique(next.markers.begin(),next.markers.end()),next.markers.end());
            editor->change(next,index,position,"添加分析标记");dlg.accept();
        });
        QObject::connect(split,&QPushButton::clicked,&dlg,[&] {
            auto times=selected();
            if (times.isEmpty()) return;
            times.removeAll(start);
            if (times.isEmpty()) {status->setText("片段边界无需分割");return;}
            run({},times);
        });
        QObject::connect(table,&QTableWidget::cellDoubleClicked,&dlg,[&](int row,int) {
            if (revision==editor->liveRevision) editor->seek(table->item(row,0)->data(Qt::UserRole).toLongLong());
        });
        dlg.exec();task->cancel=true;
    });
}
