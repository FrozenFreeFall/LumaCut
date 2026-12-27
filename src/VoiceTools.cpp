#include "VoiceTools.h"
#include "MediaReader.h"
#include <QDataStream>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <cmath>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#include <sapi.h>
#endif

namespace VoiceTools {
namespace {
constexpr int sampleRate=16000;
QString number(double v) {return QString::number(v,'f',6);}
QStringList tempo(double factor) {
    QStringList filters;
    while (factor>2.) {filters<<"atempo=2";factor/=2.;}
    while (factor<.5) {filters<<"atempo=0.5";factor*=2.;}
    if (qAbs(factor-1.)>1e-7) filters<<"atempo="+number(factor);
    return filters;
}
bool run(const QString &name,const QStringList &args,QByteArray &out,QByteArray &log,QString &error,
         const Progress &advance,const QByteArray &input={}) {
    const auto tool=toolPath(name);
    if (tool.isEmpty()) {error="找不到 "+name;return false;}
    QProcess child;
    child.start(tool,args);
    if (!child.waitForStarted(10000)) {error=child.errorString();return false;}
    if (!input.isEmpty()) child.write(input);
    child.closeWriteChannel();
    out.clear();log.clear();
    QElapsedTimer clock;
    clock.start();
    do {
        child.waitForFinished(80);
        out+=child.readAllStandardOutput();
        log+=child.readAllStandardError();
        if (log.size()>65536) log=log.right(65536);
        if (clock.elapsed()>3600000 || (advance && !advance(0))) {
            child.kill();child.waitForFinished();
            error=clock.elapsed()>3600000?"音频处理超时":"已取消";
            return false;
        }
    } while(child.state()!=QProcess::NotRunning);
    if (child.exitStatus()!=QProcess::NormalExit || child.exitCode()) {
        error=QString::fromUtf8(log.right(700)).trimmed();
        if (error.isEmpty()) error=name+" 音频处理失败";
        return false;
    }
    return true;
}
#ifdef Q_OS_WIN
template<class T> struct ComPtr {
    T *p=nullptr;
    ComPtr()=default;
    ComPtr(const ComPtr &)=delete;
    ComPtr &operator=(const ComPtr &)=delete;
    ~ComPtr(){if (p) p->Release();}
    T *operator->() const {return p;}
};
struct Apartment {
    HRESULT hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    ~Apartment(){if (SUCCEEDED(hr)) CoUninitialize();}
};
QString value(ISpDataKey *key,LPCWSTR name=nullptr) {
    WCHAR *raw=nullptr;
    if (FAILED(key->GetStringValue(name,&raw))) return {};
    const auto s=QString::fromWCharArray(raw);
    CoTaskMemFree(raw);
    return s;
}
bool enumerate(QVector<Voice> &list,QString &error,const QString &id={},ISpVoice *speaker=nullptr) {
    ComPtr<ISpObjectTokenCategory> category;
    ComPtr<IEnumSpObjectTokens> tokens;
    if (FAILED(CoCreateInstance(CLSID_SpObjectTokenCategory,nullptr,CLSCTX_INPROC_SERVER,
                                 IID_ISpObjectTokenCategory,reinterpret_cast<void**>(&category.p))) ||
        FAILED(category->SetId(SPCAT_VOICES,FALSE)) || FAILED(category->EnumTokens(nullptr,nullptr,&tokens.p))) {
        error="无法枚举 Windows 已安装的语音包。";return false;
    }
    for (;;) {
        ComPtr<ISpObjectToken> token;
        if (tokens->Next(1,&token.p,nullptr)!=S_OK) break;
        WCHAR *raw=nullptr;
        if (FAILED(token->GetId(&raw))) continue;
        const auto key=QString::fromWCharArray(raw).section('\\',-1);
        CoTaskMemFree(raw);
        ComPtr<ISpDataKey> attributes;
        QString language;
        if (SUCCEEDED(token->OpenKey(L"Attributes",&attributes.p))) {
            bool ok=false;
            const auto lang=value(attributes.p,L"Language").section(';',0,0).toUInt(&ok,16);
            WCHAR locale[LOCALE_NAME_MAX_LENGTH];
            if (ok && LCIDToLocaleName(lang,locale,LOCALE_NAME_MAX_LENGTH,0))
                language=QString::fromWCharArray(locale);
        }
        list.append({key,value(token.p),language});
        if (speaker && (id.isEmpty() || key==id)) {
            if (SUCCEEDED(speaker->SetVoice(token.p))) return true;
            error="无法使用所选音色 "+key;return false;
        }
    }
    if (speaker) error="未安装该 Windows 音色，请先用 voice.list 列出可用语音包。";
    return speaker==nullptr;
}

bool speak(ISpVoice *speaker,const QString &text,QByteArray &pcm,QString &error,const Progress &advance) {
    // SPDFID_WaveFormatEx is declared but not exported by MinGW's libsapi.
    static constexpr GUID wave={0xc31adbae,0x527f,0x4ff5,{0xa2,0x30,0xf6,0x2b,0xb6,0x1f,0xf7,0x0c}};
    const WAVEFORMATEX format{WAVE_FORMAT_PCM,1,sampleRate,sampleRate*2,2,16,0};
    ComPtr<IStream> data;
    ComPtr<ISpStream> output;
    auto ok=[&](HRESULT hr,const QString &stage){
        if (SUCCEEDED(hr)) return true;
        error=QString("Windows SAPI %1失败（0x%2）。").arg(stage).arg(quint32(hr),8,16,QChar('0'));
        if (hr==E_ACCESSDENIED) error+=" Windows 安全设置限制了本地语音合成，可使用已有录音对齐字幕。";
        return false;
    };
    if (!ok(CreateStreamOnHGlobal(nullptr,TRUE,&data.p),"申请内存") ||
        !ok(CoCreateInstance(CLSID_SpStream,nullptr,CLSCTX_INPROC_SERVER,IID_ISpStream,reinterpret_cast<void**>(&output.p)),"创建语音流") ||
        !ok(output->SetBaseStream(data.p,wave,&format),"设置采样格式") || !ok(speaker->SetOutput(output.p,FALSE),"设置输出") ||
        !ok(speaker->Speak(text.toStdWString().c_str(),SPF_ASYNC|SPF_IS_NOT_XML,nullptr),"合成语音")) return false;
    QElapsedTimer clock;
    clock.start();
    HRESULT status;
    while ((status=speaker->WaitUntilDone(60))==S_FALSE) {
        if (clock.elapsed()>180000 || (advance && !advance(0))) {
            speaker->Speak(nullptr,SPF_PURGEBEFORESPEAK,nullptr);
            error=clock.elapsed()>180000?"语音合成超时":"已取消";return false;
        }
    }
    STATSTG stats{};
    if (FAILED(status) || FAILED(data->Stat(&stats,STATFLAG_NONAME)) ||
        !stats.cbSize.QuadPart || stats.cbSize.QuadPart>64*1024*1024) {
        error="音色未生成可用语音，请检查文本语言和长度。";return false;
    }
    pcm.resize(qsizetype(stats.cbSize.QuadPart));
    ULONG size=0;
    if (FAILED(data->Seek(LARGE_INTEGER{},STREAM_SEEK_SET,nullptr)) ||
        FAILED(data->Read(pcm.data(),ULONG(pcm.size()),&size)) || size!=ULONG(pcm.size())) {
        error="无法读取合成的语音。";return false;
    }
    return true;
}
#endif
}

QVector<Voice> voices(QString &error) {
    error.clear();
    QVector<Voice> list;
#ifdef Q_OS_WIN
    Apartment apt;
    enumerate(list,error);
#endif
    return list;
}

qint64 synthesize(const QVector<Clip> &cues,const QString &path,const QString &voice,int rate,bool align,
                  QString &error,const Progress &advance,const QVector<Clip> &recordings) {
    error.clear();
    if (cues.isEmpty() || (!align && cues.size()!=1) ||
        (!recordings.isEmpty() && recordings.size()!=cues.size())) {
        error="配音内容和字幕条数不匹配。";return -1;
    }
#ifdef Q_OS_WIN
    Apartment apt;
    ComPtr<ISpVoice> speaker;
    if (recordings.isEmpty()) {
        if (FAILED(CoCreateInstance(CLSID_SpVoice,nullptr,CLSCTX_INPROC_SERVER,IID_ISpVoice,reinterpret_cast<void**>(&speaker.p)))) {
            error="无法启动 Windows SAPI。";return -1;
        }
        QVector<Voice> list;
        if (!enumerate(list,error,voice,speaker.p)) return -1;
        if (FAILED(speaker->SetRate(rate))) {error="无效语速";return -1;}
    }
#else
    Q_UNUSED(voice) Q_UNUSED(rate)
    if (recordings.isEmpty()) {error="本地 SAPI 配音仅支持 Windows。";return -1;}
#endif
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(QByteArray(44,0))!=44) {
        error=file.errorString();return -1;
    }
    qint64 bytes=0;
    const auto pad=[&](qint64 target){
        static const QByteArray zeros(65536,0);
        while (target>bytes) {
            const auto n=qMin<qint64>(zeros.size(),target-bytes);
            if (file.write(zeros.constData(),n)!=n) {error=file.errorString();return false;}
            bytes+=n;
        }
        return true;
    };
    for (int i=0;i<cues.size();++i) {
        const auto &cue=cues.at(i);
        const auto start=align?cue.startMs*32:0,end=align?start+cue.duration()*32:0;
        if (start<bytes || end>4000000000LL || cue.caption.trimmed().isEmpty() ||
            cue.caption.size()>4096 || cue.caption.contains(QChar::Null)) {
            error="字幕不能重叠，单句 1 至 4096 个字符，配音时间线最长约 34 小时。";return -1;
        }
        const auto step=[&](int){return !advance || advance(int(100LL*i/cues.size()));};
        if (!step(0)) {error="已取消";return -1;}
        QByteArray pcm;
        if (!recordings.isEmpty()) {
            const auto &clip=recordings.at(i);
            const auto stream=QString::number(qBound(0,clip.fx.value("audioStream").toInt(),qMax(0,clip.media.audioStreams-1)));
            if (!clip.media.hasAudio || clip.freeze || clip.duration()>1800000 || clip.speed<=0 || clip.outMs-clip.inMs>1800000) {
                error="配音素材需为 30 分钟内的有声片段。";return -1;
            }
            auto filters=tempo(clip.speed);
            if (clip.reverse) filters.prepend("areverse");
            filters<<"aresample=16000";
            QByteArray log;
            if (!run("ffmpeg",{"-v","error","-nostdin","-protocol_whitelist","file,pipe",
                     "-ss",number(clip.inMs/1000.),"-t",number((clip.outMs-clip.inMs)/1000.),"-i",clip.media.path,
                     "-map","0:a:"+stream,"-vn","-ac","1","-af",filters.join(','),"-f","s16le","pipe:1"},
                     pcm,log,error,step)) return -1;
            if (pcm.isEmpty()) {error="配音素材没有可用的声音。";return -1;}
        }
#ifdef Q_OS_WIN
        else if (!speak(speaker.p,cue.caption,pcm,error,step)) return -1;
#endif
        if (align && pcm.size()>end-start) {
            const double speed=double(pcm.size())/(end-start);
            if (speed>4.0) {
                error=QString("第 %1 条字幕过短，配音需要超过 4 倍速，请延长字幕或提高语速。").arg(i+1);
                return -1;
            }
            QByteArray fitted,log;
            if (!run("ffmpeg",{"-v","error","-f","s16le","-ar","16000","-ac","1","-i","pipe:0",
                       "-af",tempo(speed).join(','),"-f","s16le","pipe:1"},fitted,log,error,step,pcm)) return -1;
            if (fitted.isEmpty()) {error="配音过短，无法变速。";return -1;}
            pcm=fitted.left(end-start);
        }
        if (!pad(start)) return -1;
        if (file.write(pcm)!=pcm.size()) {error=file.errorString();return -1;}
        bytes+=pcm.size();
        if (align && !pad(end)) return -1;
    }
    if (!file.seek(0)) {error=file.errorString();return -1;}
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF",4);out<<quint32(36+bytes);out.writeRawData("WAVEfmt ",8);
    out<<quint32(16)<<quint16(1)<<quint16(1)<<quint32(sampleRate)<<quint32(2*sampleRate)<<quint16(2)<<quint16(16);
    out.writeRawData("data",4);out<<quint32(bytes);
    if (out.status()!=QDataStream::Ok || !file.commit()) {error=file.errorString();return -1;}
    return bytes/32;

}

bool process(const Clip &c,const QString &dest,const Processing &o,Loudness &levels,
             QString &error,const Progress &advance) {
    error.clear();
    if (!c.media.hasAudio || c.freeze || c.outMs<=c.inMs || c.speed<=0 || !std::isfinite(c.speed)) {
        error="请选择有声音的片段。";return false;
    }
    const auto stream=QString::number(qBound(0,c.fx.value("audioStream").toInt(),qMax(0,c.media.audioStreams-1)));
    const QStringList input{"-v","info","-nostdin","-hide_banner","-nostats","-protocol_whitelist","file,pipe",
                            "-ss",number(c.inMs/1000.),"-t",number((c.outMs-c.inMs)/1000.),"-i",c.media.path,
                            "-map","0:a:"+stream,"-vn"};
    QStringList filters;
    if (c.reverse) filters<<"areverse";
    filters+=tempo(c.speed);
    QByteArray out,log;
    if (!o.channel.isEmpty()) {
        if (!run("ffprobe",{"-v","error","-protocol_whitelist","file,pipe","-select_streams","a:"+stream,
                       "-show_entries","stream=channels","-of","csv=p=0",c.media.path},out,log,error,advance)) return false;
        if (out.trimmed().toInt()!=2) {error="中置/侧声道提取只适用于双声道素材。";return false;}
        filters<<(o.channel=="center"?"pan=mono|c0=0.5*c0+0.5*c1":"pan=mono|c0=0.5*c0-0.5*c1");
    }
    filters<<"aresample=48000";
    if (o.denoise) filters<<"afftdn=nr=12:nf=-38:tn=1";
    if (o.enhance) filters<<"highpass=f=80"<<"equalizer=f=3100:width_type=q:width=1.1:g=3"
                          <<"acompressor=threshold=0.125:ratio=2.5:attack=12:release=140:makeup=1.4";
    if (dest.isEmpty() || o.normalize) {
        const auto effect="loudnorm=I="+number(o.lufs)+":TP="+number(o.peak)+":LRA=11";
        auto analysis=filters;
        analysis<<(effect+":print_format=json");
        if (!run("ffmpeg",input+QStringList{"-af",analysis.join(','),"-f","null","-"},out,log,error,advance)) return false;
        auto start=log.lastIndexOf('{'),end=log.lastIndexOf('}');
        const auto data=QJsonDocument::fromJson(log.mid(start,end-start+1)).object();
        auto get=[&](QString key,double &value){
            bool ok=false;
            value=data[key].toString().toDouble(&ok);
            return ok && std::isfinite(value);
        };
        if (!get("input_i",levels.integrated) || !get("input_tp",levels.truePeak) ||
            !get("input_lra",levels.range) || !get("input_thresh",levels.threshold) ||
            !get("target_offset",levels.offset)) {
            error="无法测量有效响度，音频可能过短或接近静音。";return false;
        }
        if (dest.isEmpty()) return true;
        filters<<(effect+":measured_I="+number(levels.integrated)+":measured_TP="+number(levels.truePeak)
                  +":measured_LRA="+number(levels.range)+":measured_thresh="+number(levels.threshold)
                  +":offset="+number(levels.offset)+":linear=true");
    }
    const auto update=[&](int){return !advance || advance(o.normalize?50:0);};
    return run("ffmpeg",input+QStringList{"-af",filters.join(','),"-t",number(c.duration()/1000.),"-ar","48000",
                  "-c:a","pcm_s24le","-f","wav","-rf64","auto","-n",dest},out,log,error,update);
}
} // namespace VoiceTools
