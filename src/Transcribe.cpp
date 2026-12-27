#include "Transcribe.h"
#include "Exporter.h"
#include "MediaReader.h"

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QSet>
#include <QUuid>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QVBoxLayout>
#include <memory>
#include <utility>

namespace {
bool hasAudio(const Project &project) {
    for (const auto &clip : project.clips) {
        if (!clip.media.hasAudio || clip.track < 0 || clip.track >= project.tracks.size() ||
            project.tracks.at(clip.track).muted || clip.freeze) continue;
        if (clip.volume > 0) return true;
        for (const auto &key : clip.keys) if (key.volume > 0) return true;
    }
    return false;
}
} // namespace

// whisper.cpp full JSON contains token offsets in milliseconds. Only
// interpolate within a token, and skip cues where token text differs.
void attachTranscriptionTimestamps(const QString &path,QVector<Clip> &cues) {
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly) || f.size()>64*1024*1024) return;
    const QByteArray data=f.readAll();
    // A BPE token can be only the first byte(s) of a CJK character. Some
    // whisper.cpp versions write those bytes verbatim to JSON. If needed,
    // preserve each raw byte via Latin-1 and decode only after joining tokens.
    const bool splitUtf8=!data.isValidUtf8();
    const auto doc=QJsonDocument::fromJson(splitUtf8 ? QString::fromLatin1(data).toUtf8() : data);
    const auto segments=doc.object()["transcription"].toArray();
    if(segments.size()!=cues.size()) return;
    const QRegularExpression spaces("\\s+");
    struct Token {
        qint64 start,end;
        qsizetype firstByte;
        int glyphs=0;
    };
    for(int i=0;i<cues.size();++i) {
        auto &cue=cues[i];
        const auto raw=segments.at(i).toObject()["tokens"].toArray();
        QVector<Token> tokens;
        QByteArray bytes;
        for(const auto &item:raw) {
            const auto tok=item.toObject();
            const auto offsets=tok["offsets"].toObject();
            const auto start=offsets["from"].toInteger(-1);
            const auto end=offsets["to"].toInteger(-1);
            const auto text=tok["text"].toString();
            if(text.isEmpty() || (text.startsWith("[_") && text.endsWith("]"))) continue;
            if(start<0 || end<start || (!tokens.isEmpty() && start<tokens.last().start)) {
                tokens.clear(); break;
            }
            tokens<<Token{start,end,bytes.size()};
            bytes+=splitUtf8 ? text.toLatin1() : text.toUtf8();
        }
        if(tokens.isEmpty() || !bytes.isValidUtf8()) continue;
        const auto decoded=QString::fromUtf8(bytes);
        if(QString(decoded).remove(spaces)!=QString(cue.caption).remove(spaces)) continue;
        QTextBoundaryFinder boundaries(QTextBoundaryFinder::Grapheme,decoded);
        qsizetype byte=0,last=0,index=0;
        for(auto end=boundaries.toNextBoundary();end>=0;end=boundaries.toNextBoundary()) {
            while(index+1<tokens.size() && byte>=tokens.at(index+1).firstByte) ++index;
            auto glyph=decoded.mid(last,end-last);
            if(!glyph.trimmed().isEmpty()) ++tokens[index].glyphs;
            byte+=glyph.toUtf8().size();
            last=end;
        }
        QVariantList times;
        for(const auto &t:std::as_const(tokens))
            for(int j=0;j<t.glyphs;++j)
                times<<qBound<qint64>(0,t.start-cue.startMs+(t.end-t.start)*j/t.glyphs,cue.duration()-1);
        if(times.size()>1 && times.last().toLongLong()>0) {
            cue.fx["glyphMs"]=times;
            cue.highlight=true;
        }
    }
}

namespace {
class TranscribeDialog final : public QDialog {
public:
    QVector<Clip> resultCues;

    TranscribeRegion region;
    TranscribeDialog(QWidget *parent, const Project &project, int selected)
        : QDialog(parent), source(project), selectedIndex(selected) {
        setWindowTitle("自动字幕 · 本地语音识别");
        setMinimumWidth(520);
        resize(600, 390);
        auto *box = new QVBoxLayout(this);
        box->setContentsMargins(20,18,20,18);
        box->setSpacing(12);
        auto *hint = new QLabel("选择本机可信的 whisper.cpp 命令行程序及 GGML 语音模型。"
                                "音频在本地处理，应用不会下载模型或上传素材。");
        hint->setWordWrap(true);
        box->addWidget(hint);
        fields = new QWidget;
        auto *form = new QFormLayout(fields);
        form->setContentsMargins(0,0,0,0);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        input = new QComboBox;
        input->setObjectName("transcribeSource");
        input->addItems({"当前工程 · 混合未静音轨道", "外部音视频 · 从零秒开始"});
        QSet<int> used;
        for(const auto &c : source.clips) if(c.media.hasAudio && !c.freeze) used.insert(c.track);
        for(int i=0;i<source.tracks.size();++i) if(used.contains(i))
            input->addItem("仅识别 · "+source.tracks.at(i).name,i);
        if(selected>=0 && selected<source.clips.size() && source.clips[selected].media.hasAudio)
            input->addItem("仅当前片段",-1);
        input->setCurrentIndex(hasAudio(source) ? 0 : 1);
        form->addRow("音频来源", input);
        marked=new QCheckBox("仅识别 I/O 标记区间");
        marked->setObjectName("recognizeRange");
        const bool hasSelection=source.rangeIn>=0 && source.rangeOut>source.rangeIn && source.rangeOut<=source.duration();
        marked->setEnabled(hasSelection);
        protect=new QCheckBox("保留手工输入、导入与已校对的字幕");
        protect->setChecked(true);
        timed=new QCheckBox("按识别词元时间高亮（需要支持完整 JSON 的 whisper.cpp）");
        form->addRow("",marked);
        form->addRow("",protect);
        timed->setObjectName("tokenTiming");
        form->addRow("",timed);
        auto fileRow = [this,form](const QString &title, const QString &filter, const QString &id,
                                  QPushButton **browse = nullptr) {
            auto *row = new QHBoxLayout;
            auto *edit = new QLineEdit;
            edit->setObjectName(id);
            auto *pick = new QPushButton("浏览…");
            if (browse) *browse = pick;
            pick->setAutoDefault(false);
            row->addWidget(edit,1);
            row->addWidget(pick);
            form->addRow(title, row);
            connect(pick,&QPushButton::clicked,this,[this,edit,filter,title] {
                const auto path = QFileDialog::getOpenFileName(this, title, edit->text(), filter);
                if (!path.isEmpty()) edit->setText(QDir::toNativeSeparators(path));
            });
            return edit;
        };
        QPushButton *externalPick = nullptr;
        external = fileRow("外部文件",
            "音视频 (*.mp3 *.wav *.m4a *.aac *.flac *.ogg *.opus *.mp4 *.mov *.mkv *.avi *.webm);;所有文件 (*)",
            "transcribeMedia", &externalPick);
        auto enableFile = [this,externalPick,hasSelection](int i) {
            marked->setEnabled(hasSelection && i!=1);
            external->setEnabled(i == 1);
            externalPick->setEnabled(i == 1);
        };
        connect(input,&QComboBox::currentIndexChanged,this,enableFile);
        enableFile(input->currentIndex());
        program = fileRow("识别程序", "whisper-cli (whisper-cli.exe);;应用程序 (*.exe);;所有文件 (*)", "transcribeProgram");
        model = fileRow("语音模型", "GGML 模型 (*.bin);;所有文件 (*)", "transcribeModel");
        program->setPlaceholderText("whisper-cli.exe");
        model->setPlaceholderText("如 ggml-base.bin，中文请使用多语言模型");
        language = new QComboBox;
        language->setObjectName("transcribeLanguage");
        language->addItem("自动检测", "auto");
        language->addItem("中文", "zh");
        language->addItem("英语", "en");
        language->addItem("日语", "ja");
        language->addItem("韩语", "ko");
        form->addRow("原声语言", language);
        remember = new QCheckBox("记住程序、模型路径和语言");
        form->addRow("",remember);
        box->addWidget(fields);
        QSettings settings;
        settings.beginGroup("transcription");
        const QDir bundled(QCoreApplication::applicationDirPath()+"/whisper");
        const auto cli = bundled.filePath("whisper-cli.exe");
        const auto weights = bundled.filePath("ggml-tiny.bin");
        program->setText(settings.value("program",QFileInfo(cli).isFile() ? cli : toolPath("whisper-cli")).toString());
        model->setText(settings.value("model",QFileInfo(weights).isFile() ? weights : QString{}).toString());
        language->setCurrentIndex(qMax(0,language->findData(settings.value("language","auto"))));
        remember->setChecked(settings.value("remember",true).toBool());
        status = new QLabel("成功后替换所选区间的 T1 识别字幕，可撤销。");
        status->setObjectName("transcribeStatus");
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        box->addWidget(status);
        progress = new QProgressBar;
        progress->setValue(0);
        box->addWidget(progress);
        details = new QPlainTextEdit;
        details->setReadOnly(true);
        details->setMaximumHeight(105);
        details->setStyleSheet("background:#14171e; color:#ffd2c7; border:0; padding:5px;");
        details->hide();
        box->addWidget(details);
        auto *buttons = new QHBoxLayout;
        buttons->addStretch();
        cancel = new QPushButton("取消");
        begin = new QPushButton("开始识别");
        begin->setObjectName("accent");
        begin->setDefault(true);
        buttons->addWidget(cancel);
        buttons->addWidget(begin);
        box->addLayout(buttons);
        connect(cancel,&QPushButton::clicked,this,&TranscribeDialog::reject);
        connect(begin,&QPushButton::clicked,this,[this]{ start(); });
        connect(&mix,&Exporter::progress,this,[this](int percent){ progress->setValue(percent/4); });
        connect(&mix,&Exporter::finished,this,[this](bool ok,const QString &info) {
            if (stopping) return closeCancelled();
            if (!ok) return fail("工程音频混合失败",info);
            convert(work->filePath("mix.wav"));
        });
        process.setStandardInputFile(QProcess::nullDevice());
        process.setProcessChannelMode(QProcess::MergedChannels);
        connect(&process,&QProcess::readyReadStandardOutput,this,[this]{ readOutput(); });
        connect(&process,&QProcess::started,this,[this]{ if (stopping) process.kill(); });
        connect(&process,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            if (stopping) return closeCancelled();
            fail("无法启动 " + QFileInfo(process.program()).fileName(),process.errorString());
        });
        connect(&process,&QProcess::finished,this,[this](int code,QProcess::ExitStatus exit) {
            if (stopping) return closeCancelled();
            readOutput();
            if (code != 0 || exit != QProcess::NormalExit)
                return fail(QString("%1 执行失败，退出码 %2").arg(QFileInfo(process.program()).fileName()).arg(code),
                            QString::fromUtf8(log).trimmed());
            if (stage == Stage::Convert) return recognize();
            QString error;
            const auto captions = work->filePath("captions.srt");
            if (!QFileInfo(captions).isFile() || !QFileInfo(captions).size())
                return fail("没有生成字幕，请确认音频中有人声且程序支持 SRT 输出。",QString::fromUtf8(log));
            if (!readSrt(captions,resultCues,error))
                return fail("无法识别字幕内容",error + "\n" + QString::fromUtf8(log));
            if(timed->isChecked()) attachTranscriptionTimestamps(work->filePath("captions.json"),resultCues);
            for(auto &cue : resultCues) {
                cue.startMs+=region.start;
                if(region.end>0) cue.outMs=qMin(cue.outMs,region.end-cue.startMs);
                cue.fx["asr"]=true;
            }
            resultCues.removeIf([](const Clip &c){ return c.outMs<=0; });
            if(resultCues.isEmpty()) return fail("识别结果超出所选区间。");
            if(!region.end) {
                for(const auto &cue : std::as_const(resultCues))
                    region.end=qMax(region.end,cue.startMs+cue.duration());
            }
            progress->setValue(100);
            accept();
        });
    }

private:
    enum class Stage { Idle, Mix, Convert, Recognize };
    Stage stage = Stage::Idle;
    const Project &source;
    QWidget *fields;
    QComboBox *input, *language;
    QLineEdit *external, *program, *model;
    QCheckBox *remember, *protect, *marked, *timed;
    int selectedIndex;
    QProgressBar *progress;
    QPlainTextEdit *details;
    QLabel *status;
    QPushButton *begin, *cancel;
    std::unique_ptr<QTemporaryDir> work;
    Exporter mix;
    QProcess process;
    QString ffmpeg, executable, modelFile;
    QByteArray log;
    bool stopping = false;

    void reject() override {
        if (stage == Stage::Idle) return QDialog::reject();
        stopping = true;
        cancel->setEnabled(false);
        status->setText("正在取消识别…");
        if (mix.isRunning()) mix.cancel();
        else if (process.state() != QProcess::NotRunning) process.kill();
        else closeCancelled();
    }

    void closeCancelled() {
        work.reset();
        QDialog::reject();
    }

    void fail(const QString &message, const QString &diagnostics = {}) {
        stage = Stage::Idle;
        work.reset();
        status->setText(message);
        details->setPlainText(diagnostics.trimmed());
        details->setVisible(!diagnostics.trimmed().isEmpty());
        progress->setRange(0,100);
        progress->setValue(0);
        begin->setEnabled(true);
        fields->setEnabled(true);
    }

    void start() {
        if (stage != Stage::Idle) return;
        const bool useMix=input->currentIndex()!=1;
        region={0,useMix?source.duration():0,protect->isChecked()};
        Project mixSource=source;
        if(useMix && marked->isChecked()) {
            region.start=source.rangeIn; region.end=source.rangeOut;
        }
        if(input->currentIndex()>1) {
            const int track=input->currentData().toInt();
            for(int i=0;i<mixSource.tracks.size();++i)
                mixSource.tracks[i].muted=(track>=0 ? i!=track : i!=source.clips[selectedIndex].track);
            if(track<0) {
                const auto start=source.startOf(selectedIndex);
                region.start=qMax(region.start,start);
                region.end=qMin(region.end,start+source.clips[selectedIndex].duration());
                for(int i=0;i<mixSource.clips.size();++i)
                    if(i!=selectedIndex) mixSource.clips[i].media.hasAudio=false;
            }
        }
        if(useMix && region.start>=region.end) return fail("所选片段不在标记区间内。");
        const QFileInfo media(external->text().trimmed());
        if (useMix && !hasAudio(mixSource)) return fail("当前工程没有可用原声或未静音的音频片段。");
        if (!useMix && (!media.isFile() || !media.isReadable())) return fail("请选择可读取的音视频文件。");
        const QFileInfo cli(program->text().trimmed());
        const QFileInfo weights(model->text().trimmed());
        if (!cli.isFile() || !cli.isExecutable()) return fail("请选择有效的 whisper-cli 可执行程序。");
        if (!weights.isFile() || !weights.isReadable() || weights.size() < 1)
            return fail("请选择可读取的本地 GGML 模型文件。");
        ffmpeg = toolPath("ffmpeg");
        if (ffmpeg.isEmpty()) return fail("无法找到 ffmpeg.exe。");
        work = std::make_unique<QTemporaryDir>();
        if (!work->isValid()) return fail("无法创建临时目录",work->errorString());
        executable = cli.absoluteFilePath();
        modelFile = weights.absoluteFilePath();
        QSettings settings;
        settings.beginGroup("transcription");
        settings.setValue("remember",remember->isChecked());
        if (remember->isChecked()) {
            // Keep bundled paths relative to the executable when the portable
            // installation moves. Persist explicit user overrides only.
            const QDir bundled(QCoreApplication::applicationDirPath()+"/whisper");
            if (executable == bundled.filePath("whisper-cli.exe")) settings.remove("program");
            else settings.setValue("program",executable);
            if (modelFile == bundled.filePath("ggml-tiny.bin")) settings.remove("model");
            else settings.setValue("model",modelFile);
            settings.setValue("language",language->currentData());
        } else {
            for (const auto *key : {"program","model","language"}) settings.remove(key);
        }
        begin->setEnabled(false);
        fields->setEnabled(false);
        details->hide();
        process.setWorkingDirectory(work->path());
        if (!useMix) return convert(media.absoluteFilePath());
        stage = Stage::Mix;
        status->setText("正在混合工程音频…");
        ExportOptions opts;
        opts.startMs=region.start; opts.endMs=region.end;
        mix.start(mixSource,work->filePath("mix.wav"),ffmpeg,opts);
    }

    void convert(const QString &path) {
        stage = Stage::Convert;
        status->setText("正在提取 16 kHz 单声道音频…");
        progress->setRange(0,0);
        log.clear();
        process.start(ffmpeg, {"-nostdin","-v","error","-progress","pipe:1","-nostats",
            "-protocol_whitelist","file,pipe","-i",path,"-map","0:a:0","-vn","-ar","16000",
            "-ac","1","-c:a","pcm_s16le","-map_metadata","-1","speech.wav"});
    }

    void recognize() {
        if (QFileInfo(work->filePath("speech.wav")).size() <= 44)
            return fail("没有提取到可识别的音频。",QString::fromUtf8(log));
        stage = Stage::Recognize;
        log.clear();
        status->setText("正在加载模型并识别语音…");
        progress->setRange(0,100);
        progress->setValue(30);
        QStringList args{"-m",modelFile,"-f","speech.wav","-l",language->currentData().toString(),
                         "-pp","-osrt","-of","captions"};
        if(timed->isChecked()) args<<"-ojf"<<"-ml"<<"80";
        process.start(executable,args);
    }

    void readOutput() {
        log = (log + process.readAllStandardOutput()).right(8192);
        const auto output = QString::fromUtf8(log);
        if (stage == Stage::Recognize) {
            static const QRegularExpression expression(R"(progress\s*=\s*(\d{1,3})\s*%)",
                                                        QRegularExpression::CaseInsensitiveOption);
            auto matches = expression.globalMatch(output);
            while (matches.hasNext()) {
                const int pct = qMin(100,matches.next().captured(1).toInt());
                progress->setValue(qMax(progress->value(),30 + pct*69/100));
            }
        } else {
            static const QRegularExpression expression(R"(out_time_us=(\d+))");
            auto matches = expression.globalMatch(output);
            qint64 ms = 0;
            while (matches.hasNext()) ms = matches.next().captured(1).toLongLong()/1000;
            if (ms > 0) status->setText("正在提取音频    " + timeCode(ms));
        }
    }
};
} // namespace

bool transcribeAudio(QWidget *parent, const Project &project, QVector<Clip> &cues, TranscribeRegion *region, int selected) {
    TranscribeDialog dialog(parent,project,selected);
    if (dialog.exec() != QDialog::Accepted || dialog.resultCues.isEmpty()) return false;
    if(region) *region=dialog.region;
    cues = std::move(dialog.resultCues);
    return true;
}

int replaceTranscription(Project &project,const QVector<Clip> &cues,const TranscribeRegion &region) {
    if(cues.isEmpty() || region.end<=region.start || project.tracks.at(3).locked) return -1;
    QVector<Clip> kept;
    QVector<QPair<qint64,qint64>> protectedRanges;
    for(const auto &old : std::as_const(project.clips)) {
        const auto end=old.startMs+old.duration();
        if(old.track!=3 || !old.isText() || (old.fx.value("adjustment").toBool() || old.fx.contains("shape"))
            || end<=region.start || old.startMs>=region.end) { kept<<old; continue; }
        if(region.protectManual && !old.fx.value("asr").toBool()) {
            protectedRanges.append({old.startMs,end});
            kept<<old;
            continue;
        }
        auto fragment=[&](qint64 a,qint64 b) {
            if(b<=a) return;
            auto c=old;
            c.inMs=0; c.outMs=b-a; c.speed=1; c.startMs=a;
            c.fx.remove("glyphMs");
            if(a!=old.startMs) c.id=QUuid::createUuid().toString(QUuid::WithoutBraces);
            kept<<c;
        };
        fragment(old.startMs,region.start);
        fragment(region.end,end);
    }
    std::sort(protectedRanges.begin(),protectedRanges.end());
    qint64 farthest=0;
    for(auto &pair:protectedRanges) pair.second=farthest=qMax(farthest,pair.second);
    const int index=int(kept.size());
    for(const auto &cue:cues) {
        auto pos=std::lower_bound(protectedRanges.cbegin(),protectedRanges.cend(),cue.startMs+cue.duration(),
            [](const auto &a,qint64 b){return a.first<b;});
        if(pos!=protectedRanges.cbegin() && std::prev(pos)->second>cue.startMs) continue;
        kept<<cue;
    }
    if(index==kept.size()) return -1;
    project.clips=std::move(kept);
    return index;
}
