#include "Transcribe.h"
#include "MediaReader.h"

#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QDebug>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <cstdio>
#include <cstring>

#define CHECK(expr) do { if (!(expr)) { qCritical() << __LINE__ << #expr; return 1; } } while (0)

namespace {
// Self-hosted CLI fixture: verify the actual intermediate WAV and command line.
// No model or speech-recognition accuracy is assumed by this integration test.
int cliFixture(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    const auto args = app.arguments();
    auto option = [&](const QString &key){ return args.value(args.indexOf(key)+1); };
    CHECK(args.contains("-osrt") && args.contains("-pp") && option("-l") == "zh");
    CHECK(QFile::exists(option("-m")));
    QProcess probe;
    probe.start(toolPath("ffprobe"),{"-v","error","-show_entries","stream=sample_rate,channels,codec_name",
                                    "-of","default=nw=1",option("-f")});
    CHECK(probe.waitForFinished(8000) && !probe.exitCode());
    const auto audio = probe.readAllStandardOutput();
    CHECK(audio.contains("pcm_s16le") && audio.contains("sample_rate=16000") && audio.contains("channels=1"));
    const auto mode = qEnvironmentVariable("LUMACUT_ASR_FIXTURE");
    if (mode == "fail") {
        std::fprintf(stderr,"test transcription failure\n");
        return 9;
    }
    std::fprintf(stderr,"whisper_print_progress_callback: progress = 50%%\n");
    std::fflush(stderr);
    if (mode == "cancel") QThread::msleep(10000);
    if(mode=="track") {
        CHECK(args.contains("-ojf"));
        QFile json(option("-of")+".json");
        CHECK(json.open(QIODevice::WriteOnly));
        const auto first=QString("测").toUtf8();
        // The first UTF-8 scalar was split into two model tokens.
        const auto data=QByteArray(R"({"transcription":[{"tokens":[{"text":")")+first.left(1)
            +R"(","offsets":{"from":100,"to":120}},{"text":")"+first.mid(1)
            +R"(","offsets":{"from":120,"to":180}},{"text":"试","offsets":{"from":210,"to":310}},)"
            +R"({"text":"字幕","offsets":{"from":340,"to":550}}]}]})";
        CHECK(json.write(data)==data.size());
    }
    QFile out(option("-of")+".srt");
    CHECK(out.open(QIODevice::WriteOnly));
    CHECK(out.write("1\r\n00:00:00,100 --> 00:00:00,650\r\n测试字幕\r\n") > 0);
    return 0;
}
} // namespace

int main(int argc,char **argv) {
    if (argc > 1 && !std::strcmp(argv[1],"-m")) return cliFixture(argc,argv);
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM","offscreen");
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir temp;
    CHECK(temp.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    app.setOrganizationName("LumaCutTests");
    app.setApplicationName("transcribe");
    CHECK(QSettings().fileName().startsWith(temp.path()));
    const auto ffmpeg = toolPath("ffmpeg");
    if (ffmpeg.isEmpty() || toolPath("ffprobe").isEmpty()) return 77;
    const QString wav = temp.filePath("外部素材.wav");
    CHECK(QProcess::execute(ffmpeg,{"-v","error","-nostdin","-f","lavfi","-i",
          "sine=f=360:d=1","-ar","48000","-ac","2",wav}) == 0);
    QFile model(temp.filePath("测试 模型.bin"));
    CHECK(model.open(QIODevice::WriteOnly) && model.write("test fixture") > 0);
    model.close();
    Project project;
    Clip c;
    c.track = 6;
    c.media = {wav,1000,0,0,true,MediaKind::Audio};
    c.outMs = 1000;
    project.library.append(c.media);
    project.clips.append(c);
    project.rangeIn=250;project.rangeOut=750;
    QVector<Clip> cues;
    for (const auto *scenario : {"external","mix","track","fail","cancel"}) {
        const QByteArray mode(scenario);
        qputenv("LUMACUT_ASR_FIXTURE",mode);
        QElapsedTimer elapsed;
        elapsed.start();
        QTimer poll;
        bool started = false, checked = false;
        QObject::connect(&poll,&QTimer::timeout,&app,[&] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d) return;
            if (elapsed.elapsed() > 15000) { d->reject(); return; }
            if (!started) {
                auto *cli = d->findChild<QLineEdit *>("transcribeProgram");
                auto *weights = d->findChild<QLineEdit *>("transcribeModel");
                auto *language = d->findChild<QComboBox *>("transcribeLanguage");
                if (mode == "external") {
                    cli->setText(app.applicationFilePath());
                    weights->setText(model.fileName());
                    language->setCurrentIndex(language->findData("zh"));
                } else if (cli->text() != app.applicationFilePath() || weights->text() != model.fileName() ||
                           language->currentData().toString() != "zh") {
                    d->reject();
                    return;
                }
                d->findChild<QComboBox *>("transcribeSource")->setCurrentIndex(mode == "mix" ? 0 : 1);
                if(mode=="track") {
                    auto *source=d->findChild<QComboBox *>("transcribeSource");
                    source->setCurrentIndex(source->findData(6));
                    d->findChild<QCheckBox *>("recognizeRange")->setChecked(true);
                    d->findChild<QCheckBox *>("tokenTiming")->setChecked(true);
                }
                d->findChild<QLineEdit *>("transcribeMedia")->setText(wav);
                started = true;
                d->findChild<QPushButton *>("accent")->click();
            } else if (mode == "cancel" && d->findChild<QProgressBar *>()->value() >= 60) {
                checked = true;
                d->reject();
            } else if (d->findChild<QPushButton *>("accent")->isEnabled()) {
                const auto error = d->findChild<QPlainTextEdit *>()->toPlainText();
                checked = mode == "fail" && error.contains("test transcription failure");
                if (!checked) qWarning() << error;
                d->reject();
            }
        });
        if (mode == "cancel" || mode == "fail") cues[0].caption = "保留原有字幕";
        poll.start(50);
        const bool ok = transcribeAudio(nullptr,project,cues);
        poll.stop();
        CHECK(started && cues.size() == 1);
        if (mode == "cancel" || mode == "fail") {
            CHECK(!ok && checked && cues.first().caption == "保留原有字幕");
        } else {
            CHECK(ok && cues.first().track == 3 && cues.first().caption == "测试字幕");
            CHECK(cues.first().fx.value("asr").toBool());
            if(mode=="track") {
                CHECK(cues.first().startMs==350 && cues.first().duration()==400);
                const auto glyphs=cues.first().fx.value("glyphMs").toList();
                CHECK(cues.first().highlight && glyphs.size()==4 && glyphs.at(1).toLongLong()==110 && glyphs.last().toLongLong()==345);
            }
            else { CHECK(cues.first().startMs == 100 && cues.first().duration() == 550); }
        }
    }
    return 0;
}
