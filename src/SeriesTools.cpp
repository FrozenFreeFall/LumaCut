#include "SeriesTools.h"
#include "Editor.h"
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QUrl>
#include <QUuid>

namespace {
class SeriesDialog final:public QDialog {
    QProcess worker;
    QTimer refresh;
    QLineEdit *task,*data,*folder,*report;
    QTableWidget *table;
    QProgressBar *progress;
    QLabel *status;
    QPushButton *start,*test,*retry,*pause,*stop;
    QWidget *inputs;
    QString session;
    bool paused=false,checking=false;
    QString executable() const {
#ifdef Q_OS_WIN
        return QCoreApplication::applicationDirPath()+"/LumaCut-CLI.exe";
#else
        return QCoreApplication::applicationDirPath()+"/LumaCut-CLI";
#endif
    }
    void display(const QJsonObject &doc) {
        const auto rows=doc["rows"].toArray();
        if (rows.isEmpty() || rows.size()>1000) return;
        static const QMap<QString,QString> states{{"pending","排队中"},{"failed","失败"},{"validated","预演通过"},
            {"completed","已完成"},{"partial","部分失败"},{"running","制作中"},{"paused","已暂停"},{"cancelled","已取消"}};
        const int done=doc["completed"].toInt(),failed=doc["failed"].toInt();
        progress->setRange(0,int(rows.size()));progress->setValue(done+failed);
        const auto phase=doc["state"].toString();
        status->setText(QString("%1  ·  成功 %2 集，失败 %3 集，剩余 %4 集")
            .arg(states.value(phase,phase)).arg(done).arg(failed).arg(rows.size()-done-failed));
        table->setRowCount(int(rows.size()));
        for (int i=0;i<rows.size();++i) {
            const auto row=rows.at(i).toObject();
            QStringList names;
            for (const auto &path:row["outputs"].toArray()) names.append(QFileInfo(path.toString()).fileName());
            const auto error=row["error"].toObject()["message"].toString();
            const QStringList cells{QString::number(i+1),states.value(row["state"].toString()),error.isEmpty()?names.join("、"):error};
            for (int j=0;j<cells.size();++j) {
                auto item=table->item(i,j);
                if (item && item->text()==cells.at(j)) continue;
                item=new QTableWidgetItem(cells.at(j)); item->setToolTip(cells.at(j));
                table->setItem(i,j,item);
            }
        }
    }
    QJsonObject readReport() {
        QFile file(report->text());
        if (!file.open(QIODevice::ReadOnly) || file.size()>16*1024*1024) return {};
        return QJsonDocument::fromJson(file.readAll()).object();
    }
    void running(bool active) {
        inputs->setEnabled(!active);
        for (auto b:{start,test,retry}) b->setEnabled(!active);
        pause->setEnabled(active && !checking);stop->setEnabled(active && !checking);
        paused=false;pause->setText("暂停");
        if (active && !checking) refresh.start(700); else refresh.stop();
    }
    void launch(bool dry,bool restart) {
        if (worker.state()!=QProcess::NotRunning) return;
        if (restart) {
            const auto previous=readReport();
            if (previous["format"]!="LumaCut.Series.1")
                return void(QMessageBox::warning(this,"无法重试","请先选择已有的系列制作报告。"));
            task->setText(previous["template"].toString()); data->setText(previous["data"].toString());
            folder->setText(previous["outputDir"].toString());
        }
        if (!QFileInfo(task->text()).isFile() || !QFileInfo(data->text()).isFile() || !QFileInfo(folder->text()).isDir())
            return void(QMessageBox::warning(this,"需要选择文件","请选择模板、数据表和现有输出文件夹。"));
        session=QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto dest=QDir(folder->text()).absoluteFilePath("series-"+session+".json");
        QStringList args=restart?QStringList{"queue.retry","--report",QFileInfo(report->text()).absoluteFilePath(),"--output",dest}
          :QStringList{"batch.run","--template",QFileInfo(task->text()).absoluteFilePath(),"--data",QFileInfo(data->text()).absoluteFilePath(),
                        "--output-dir",QDir(folder->text()).absolutePath(),"--report",dest};
        if (dry) args<<"--dry-run";
        args<<"--session"<<session;
        checking=dry;
        if (!dry) report->setText(dest);
        table->setRowCount(0);progress->setRange(0,0);
        status->setText(dry?"正在预演，文件不会写入…":"正在建立独立制作任务…");
        running(true);
        worker.setWorkingDirectory(QFileInfo(task->text()).absolutePath());
        worker.start(executable(),args);
    }
    void control(bool cancel) {
        auto proc=new QProcess(this);
        proc->setWorkingDirectory(worker.workingDirectory());
        const auto command=cancel?"cancel":paused?"queue.resume":"queue.pause";
        auto args=QStringList{command,"--session",session};
        if (!cancel) args<<"--report"<<report->text();
        pause->setEnabled(false);stop->setEnabled(false);
        connect(proc,&QProcess::finished,this,[this,cancel,proc](int code,QProcess::ExitStatus) {
            proc->deleteLater();
            if (worker.state()==QProcess::NotRunning) return;
            if (!code && !cancel) {
                paused=!paused;pause->setText(paused?"继续":"暂停");
                status->setText(paused?"将在当前集完成后暂停":"已请求继续制作");
            } else if (code) status->setText("操作尚未生效，请稍后重试。");
            else status->setText("正在取消任务…");
            stop->setEnabled(true);pause->setEnabled(true);
        });
        connect(proc,&QProcess::errorOccurred,this,[this,proc](QProcess::ProcessError e) {
            if (e!=QProcess::FailedToStart) return;
            proc->deleteLater();stop->setEnabled(true);pause->setEnabled(true);
        });
        proc->start(executable(),args);
    }
    void reject() override {
        if (worker.state()==QProcess::NotRunning) QDialog::reject();
        else status->setText("任务仍在执行，请先取消或等待当前任务结束。");
    }
public:
    explicit SeriesDialog(Editor *parent):QDialog(parent) {
        setWindowTitle("系列视频批量制作");resize(820,560);
        auto layout=new QVBoxLayout(this);
        auto help=new QLabel("模板用 {{列名}} 引用数据表中的值，每行生成一集。素材相对路径以模板所在目录为准。预演可检查变量、素材和输出路径。");
        help->setWordWrap(true);layout->addWidget(help);
        inputs=new QWidget;
        auto form=new QFormLayout(inputs);form->setContentsMargins(0,6,0,6);
        auto field=[&](const QString &label,const QString &filter) {
            auto line=new QLineEdit;
            auto browse=new QPushButton("选择…");
            auto row=new QHBoxLayout;row->addWidget(line);row->addWidget(browse);
            connect(browse,&QPushButton::clicked,this,[this,label,filter,line] {
                const auto file=filter.isEmpty()?QFileDialog::getExistingDirectory(this,label,line->text()):
                    QFileDialog::getOpenFileName(this,label,line->text(),filter);
                if (file.isEmpty()) return;
                line->setText(file);
                if (line==report) display(readReport());
            });
            form->addRow(label,row);return line;
        };
        task=field("任务模板","JSON 模板 (*.json)");
#ifdef LUMA_HAS_QZIP
        data=field("分集数据","数据表 (*.json *.csv *.xlsx)");
#else
        data=field("分集数据","数据表 (*.json *.csv)");
#endif
        folder=field("输出目录",{});
        report=field("制作报告","JSON 制作报告 (*.json)");
        report->setPlaceholderText("自动生成新报告，或选择历史报告重试未完成的集数");
        layout->addWidget(inputs);
        auto buttons=new QHBoxLayout;
        auto add=[&](QString text,auto fn) {
            auto b=new QPushButton(text);buttons->addWidget(b);connect(b,&QPushButton::clicked,this,fn);return b;
        };
        test=add("预演",[this]{launch(true,false);});
        start=add("开始制作",[this]{launch(false,false);});
        retry=add("从报告重试",[this]{launch(false,true);});
        buttons->addStretch();
        pause=add("暂停",[this]{control(false);});
        stop=add("取消任务",[this]{control(true);});
        add("打开目录",[this]{
            if (QFileInfo(folder->text()).isDir()) QDesktopServices::openUrl(QUrl::fromLocalFile(folder->text()));
        });
        layout->addLayout(buttons);
        progress=new QProgressBar;progress->setRange(0,1);progress->setValue(0);layout->addWidget(progress);
        status=new QLabel("每集独立保存，已有文件不会被覆盖。");status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);layout->addWidget(status);
        table=new QTableWidget(0,3);table->setHorizontalHeaderLabels({"集数","状态","输出文件或错误原因"});
        table->horizontalHeader()->setStretchLastSection(true);table->verticalHeader()->hide();
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setSelectionBehavior(QAbstractItemView::SelectRows);
        layout->addWidget(table);
        connect(&refresh,&QTimer::timeout,this,[this]{display(readReport());});
        connect(&worker,&QProcess::finished,this,[this](int,QProcess::ExitStatus) {
            running(false);
            progress->setRange(0,1);progress->setValue(0);
            const auto result=QJsonDocument::fromJson(worker.readAllStandardOutput()).object();
            if (result["success"].toBool()) display(result["data"].toObject());
            else {
                if (!checking) display(readReport());
                status->setText(result["error"].toObject()["message"].toString("批量制作进程中断，可从报告重试。"));
            }
            worker.readAllStandardError();
        });
        connect(&worker,&QProcess::errorOccurred,this,[this](QProcess::ProcessError err) {
            if (err!=QProcess::FailedToStart) return;
            running(false);progress->setRange(0,1);status->setText("无法启动程序目录中的 LumaCut-CLI，请检查安装。");
        });
        running(false);
    }
};
}
void installSeriesTools(Editor *editor,QMenu *menu) {
    menu->addAction("系列视频批量制作…",editor,[editor]{SeriesDialog dialog(editor);dialog.exec();});
}
