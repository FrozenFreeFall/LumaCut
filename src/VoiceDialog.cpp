#include "VoiceTools.h"
#include "CueReview.h"
#include "Editor.h"
#include "PaperEdit.h"
#include "Preview.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <algorithm>

namespace {
using namespace VoiceTools;
QString outputPath(QWidget *owner) {
    auto file=QFileDialog::getSaveFileName(owner,"另存新音频",{},"WAV 音频 (*.wav)",nullptr,
                                           QFileDialog::DontConfirmOverwrite);
    if (file.isEmpty()) return {};
    if (!file.endsWith(".wav",Qt::CaseInsensitive)) file+=".wav";
    if (QFileInfo::exists(file)) {
        QMessageBox::warning(owner,"保留原文件","文件已存在，请选择新的文件名。");
        return {};
    }
    return file;
}
struct Busy:QProgressDialog {
    Busy(QWidget *parent,QString title):QProgressDialog(title,"取消",0,0,parent) {
        setWindowModality(Qt::WindowModal);
        setAutoReset(false);
        show();
    }
    Progress progress() {
        return [this](int percent){
            if (percent>0) {setMaximum(100);setValue(percent);}
            QApplication::processEvents();
            return !wasCanceled();
        };
    }
};
QString report(const Loudness &level) {
    return QObject::tr("综合响度  %1 LUFS\n真峰值  %2 dBTP\n响度范围  %3 LU")
        .arg(level.integrated).arg(level.truePeak).arg(level.range);
}
QComboBox *tracks(const Project &p,int kind) {
    auto box=new QComboBox;
    for (int i=0;i<p.tracks.size();++i) if (p.trackKind(i)==kind)
        box->addItem(p.tracks.at(i).name,i);
    return box;
}
void buttons(QDialog &dialog,QFormLayout *form) {
    auto buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("导出 WAV…");
    form->addRow(buttons);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
}
}

void installVoiceTools(Editor *editor,QMenu *menu) {
    using namespace VoiceTools;
    menu->addAction("字幕检查、纠错词典与逐字高亮…",editor,[editor]{
        if (editor->importing || editor->exporting) return editor->notice("请先等待导入或导出结束。");
        editor->preview->pause();
        auto next=editor->project;
        QString error;
        if (CueReview::review(editor,next,error))
            editor->change(next,editor->selected,editor->preview->position(),"字幕词典与高亮");
        else if (!error.isEmpty()) editor->notice(error);
    });
    menu->addAction("用本地逐句翻译表生成译文轨…",editor,[editor]{
        if (editor->importing || editor->exporting) return editor->notice("请先等待导入或导出结束。");
        editor->preview->pause();
        QDialog dialog(editor);
        dialog.setWindowTitle("导入本地翻译表");
        auto form=new QFormLayout(&dialog);
        auto from=tracks(editor->project,1),to=tracks(editor->project,1);
        to->setCurrentIndex(1);
        form->addRow("原文轨",from);form->addRow("译文轨",to);
        form->addRow(new QLabel("准备 UTF-8 JSON 文件，按完整原句查找对应译文。\n例如 { \"您好！\": \"Hello!\" }\n保留原文，已有字幕占用的位置会跳过。"));
        auto buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Ok)->setText("选择翻译表…");
        form->addRow(buttons);
        QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        if (dialog.exec()!=QDialog::Accepted) return;
        auto path=QFileDialog::getOpenFileName(editor,"导入逐句翻译表",{},"JSON (*.json)");
        if (path.isEmpty()) return;
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly) || file.size()>16*1024*1024) return editor->notice("无法读取文件或超过 16 MiB。");
        auto next=editor->project;
        QString error;
        const auto items=CueReview::translate(next,from->currentData().toInt(),to->currentData().toInt(),
                                              QJsonDocument::fromJson(file.readAll()).object(),error);
        if (!error.isEmpty()) return editor->notice(error);
        int created=0,missing=0,occupied=0;
        QStringList examples;
        for (const auto &item:items) {
            if (item.created) ++created;
            if (item.reason=="missing") ++missing;
            if (item.reason=="occupied") ++occupied;
            if (!item.reason.isEmpty() && examples.size()<6) examples<<item.text.simplified().left(48);
        }
        const auto message=QString("新增 %1 句，未匹配 %2 句，位置冲突 %3 句。").arg(created).arg(missing).arg(occupied);
        if (created) editor->change(next,editor->selected,editor->preview->position(),"导入逐句译文");
        QMessageBox::information(editor,"本地翻译表",message+"\n"+examples.join('\n'));
    });
    auto save=[editor](QString path,bool add,qint64 start){
        if (add && !editor->project.tracks.at(6).locked) editor->importFiles({path},6,start);
        else editor->notice("音频已保存到 "+path+(add?"，配音轨已锁定，未自动添加。":""));
    };
    menu->addAction("分析响度与真峰值…",editor,[editor]{
        if (editor->selected<0 || editor->selected>=editor->project.clips.size()) return editor->notice("请先选择音视频片段。");
        editor->preview->pause();
        const auto clip=editor->project.clips.at(editor->selected);
        QString error;
        Loudness levels;
        Busy busy(editor,"测量源音频响度…");
        if (!process(clip,{},Processing{},levels,error,busy.progress())) return editor->notice(error);
        busy.hide();
        QMessageBox::information(editor,"源音频测量 · 不含轨道混音",report(levels));
    });
    menu->addAction("人声增强、降噪与响度标准化…",editor,[editor,save]{
        if (editor->importing || editor->exporting) return editor->notice("请先等待导入或导出结束。");
        const auto index=editor->selected;
        if (index<0 || index>=editor->project.clips.size() || !editor->project.clips.at(index).media.hasAudio)
            return editor->notice("请先选择有声音的片段。");
        editor->preview->pause();
        const auto c=editor->project.clips.at(index);
        const auto start=editor->project.startOf(index);
        QDialog box(editor);
        box.setWindowTitle("处理所选片段 · 48 kHz / 24-bit");
        auto form=new QFormLayout(&box);
        auto channel=new QComboBox;
        channel->addItem("保留源声道","");
        channel->addItem("提取中置声道（通常包含人声）","center");
        channel->addItem("提取侧声道（抑制中置）","side");
        form->addRow("双声道分离",channel);
        auto enhance=new QCheckBox("增强人声清晰度");
        auto denoise=new QCheckBox("降低底噪");
        auto normalize=new QCheckBox("双遍响度标准化");
        for (auto b:{enhance,denoise,normalize}) form->addRow(b);
        normalize->setChecked(true);
        auto value=[&](QString label,double lo,double hi,double initial) {
            auto spin=new QDoubleSpinBox;
            spin->setRange(lo,hi);spin->setSingleStep(.5);spin->setValue(initial);
            form->addRow(label,spin);
            QObject::connect(normalize,&QCheckBox::toggled,spin,&QWidget::setEnabled);
            return spin;
        };
        auto lufs=value("目标响度（LUFS）",-70,-5,-16);
        auto peak=value("真峰值上限（dBTP）",-9,0,-1.5);
        auto add=new QCheckBox("完成后添加到配音轨 A2（原声保持不变）");
        form->addRow(add);
        buttons(box,form);
        if (box.exec()!=QDialog::Accepted) return;
        const auto file=outputPath(editor);
        if (file.isEmpty()) return;
        QTemporaryDir tmp(QFileInfo(file).absolutePath()+"/.lumacut-XXXXXX");
        if (!tmp.isValid()) return editor->notice(tmp.errorString());
        const auto wave=tmp.filePath("processed.wav");
        const Processing options{enhance->isChecked(),denoise->isChecked(),normalize->isChecked(),
                                 lufs->value(),peak->value(),channel->currentData().toString()};
        QString error;
        Loudness levels;
        Busy busy(editor,"正在处理源音频…");
        if (!process(c,wave,options,levels,error,busy.progress())) return editor->notice(error);
        if (!QFile::rename(wave,file)) return editor->notice("保存失败，请检查目标文件名和目录。");
        busy.hide();
        save(file,add->isChecked(),start);
    });
    menu->addAction("本地文字配音与字幕对齐…",editor,[editor,save]{
        if (editor->importing || editor->exporting) return editor->notice("请先等待导入或导出结束。");
        editor->preview->pause();
        const auto &p=editor->project;
        QString error;
        const auto installed=voices(error);
        QDialog box(editor);
        box.setWindowTitle("本地配音 · 16 kHz 单声道");
        box.setMinimumWidth(480);
        auto form=new QFormLayout(&box);
        auto mode=new QComboBox;
        mode->addItems({"朗读字幕并对齐时间线","朗读输入的文本","将现有录音逐段对齐字幕"});
        if (installed.isEmpty()) mode->setCurrentIndex(2);
        form->addRow("来源",mode);
        auto lane=tracks(p,1);
        auto clips=tracks(p,2);
        form->addRow("字幕轨",lane);
        form->addRow("录音轨",clips);
        auto voice=new QComboBox;
        for (const auto &v:installed) voice->addItem(v.name+" · "+v.language,v.id);
        form->addRow("Windows 音色",voice);
        auto rate=new QSpinBox;
        rate->setRange(-10,10);
        form->addRow("语速",rate);
        auto text=new QPlainTextEdit;
        text->setPlaceholderText("输入要朗读的纯文本，最多 4096 个字符。");
        form->addRow(text);
        auto tip=new QLabel("字幕不能重叠。录音按起点排序，与字幕逐条对应。过长的配音将自动加速，最多 4 倍。");
        tip->setWordWrap(true);
        form->addRow(tip);
        auto add=new QCheckBox("完成后添加到配音轨 A2");
        form->addRow(add);
        auto update=[=](int i) {
            text->setVisible(i==1);lane->setEnabled(i!=1);
            clips->setEnabled(i==2);voice->setEnabled(i!=2);rate->setEnabled(i!=2);
        };
        QObject::connect(mode,&QComboBox::currentIndexChanged,&box,update);
        update(mode->currentIndex());
        buttons(box,form);
        if (box.exec()!=QDialog::Accepted) return;
        const auto type=mode->currentIndex();
        QVector<Clip> cues,recordings;
        if (type!=2 && installed.isEmpty()) return editor->notice("未找到 SAPI 音色，请安装 Windows 桌面语音包。");
        if (type==1) {
            Clip c;c.caption=text->toPlainText();
            if (c.caption.trimmed().isEmpty()) return editor->notice("请输入文字。");
            cues<<c;
        } else {
            for (const auto &r:p.subtitleRows(lane->currentData().toInt()))
                if (PaperEdit::isCue(p.clips.at(r.second))) cues<<p.clips.at(r.second);
            if (cues.isEmpty()) return editor->notice("所选轨道没有字幕。");
            if (type==2) {
                for (const auto &c:p.clips) if (c.track==clips->currentData().toInt()) recordings<<c;
                if (recordings.size()!=cues.size()) return editor->notice("录音片段数量须与字幕条数一致。");
                std::stable_sort(recordings.begin(),recordings.end(),[](const Clip &a,const Clip &b){return a.startMs<b.startMs;});
            }
        }
        const auto path=outputPath(editor);
        if (path.isEmpty()) return;
        Busy busy(editor,"正在制作配音…");
        if (synthesize(cues,path,voice->currentData().toString(),rate->value(),type!=1,error,busy.progress(),recordings)<0)
            return editor->notice(error);
        busy.hide();
        save(path,add->isChecked(),type==1?editor->preview->position():0);
    });
}
