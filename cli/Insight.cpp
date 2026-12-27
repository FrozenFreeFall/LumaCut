#include "AnalysisInternal.h"
#include <QBuffer>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <algorithm>
#include <cmath>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace cli {
namespace {
using namespace analysis;

#ifdef Q_OS_WIN
// This is a fixed WinRT adapter. The CLI never interpolates user data into
// PowerShell syntax or arguments. The adapter consumes a length-prefixed
// language tag and PNG byte streams only via an inherited stdin handle.
constexpr char recognize[] = R"OCR(
$ErrorActionPreference='Stop'
[Console]::OutputEncoding=[Text.UTF8Encoding]::new($false)
Add-Type -AssemblyName System.Runtime.WindowsRuntime
[void][Windows.Storage.Streams.IRandomAccessStream,Windows.Storage.Streams,ContentType=WindowsRuntime]
[void][Windows.Graphics.Imaging.BitmapDecoder,Windows.Graphics,ContentType=WindowsRuntime]
[void][Windows.Media.Ocr.OcrEngine,Windows.Foundation,ContentType=WindowsRuntime]
[void][Windows.Globalization.Language,Windows.Globalization,ContentType=WindowsRuntime]
$wait=([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.IsGenericMethod -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -like 'IAsyncOperation?1' })[0]
function Wait-Luma([object]$op,[type]$result) {
    $wait.MakeGenericMethod($result).Invoke($null,@($op)).GetAwaiter().GetResult()
}
$reader=[IO.BinaryReader]::new([Console]::OpenStandardInput())
$length=$reader.ReadInt32()
$engine=[Windows.Media.Ocr.OcrEngine]::TryCreateFromUserProfileLanguages()
if ($length -gt 0) {
    $tag=[Text.Encoding]::ASCII.GetString($reader.ReadBytes($length))
    $engine=[Windows.Media.Ocr.OcrEngine]::TryCreateFromLanguage([Windows.Globalization.Language]::new($tag))
} elseif (!$engine -and [Windows.Media.Ocr.OcrEngine]::AvailableRecognizerLanguages.Count -gt 0) {
    $engine=[Windows.Media.Ocr.OcrEngine]::TryCreateFromLanguage([Windows.Media.Ocr.OcrEngine]::AvailableRecognizerLanguages[0])
}
if (!$engine) { throw 'Windows OCR language pack missing' }
$count=$reader.ReadInt32()
for ($i=0; $i -lt $count; $i++) {
    $length=$reader.ReadInt32()
    $memory=[IO.MemoryStream]::new($reader.ReadBytes($length))
    $inputStream=[IO.WindowsRuntimeStreamExtensions]::AsRandomAccessStream($memory)
    $decoder=Wait-Luma ([Windows.Graphics.Imaging.BitmapDecoder]::CreateAsync($inputStream)) ([Windows.Graphics.Imaging.BitmapDecoder])
    $image=Wait-Luma ($decoder.GetSoftwareBitmapAsync()) ([Windows.Graphics.Imaging.SoftwareBitmap])
    $recognized=Wait-Luma ($engine.RecognizeAsync($image)) ([Windows.Media.Ocr.OcrResult])
    $lines=@(foreach ($line in $recognized.Lines) {
        $x1=$image.PixelWidth; $x2=0; $y1=$image.PixelHeight; $y2=0
        foreach ($word in $line.Words) {
            $r=$word.BoundingRect
            $x1=[Math]::Min([double]$x1,$r.X)
            $x2=[Math]::Max([double]$x2,$r.X+$r.Width)
            $y1=[Math]::Min([double]$y1,$r.Y)
            $y2=[Math]::Max([double]$y2,$r.Y+$r.Height)
        }
        if ($x2 -gt $x1 -and $y2 -gt $y1) {
            @{text=$line.Text; x=$x1/$image.PixelWidth; y=$y1/$image.PixelHeight;
              width=($x2-$x1)/$image.PixelWidth; height=($y2-$y1)/$image.PixelHeight}
        }
    })
    @{language=$engine.RecognizerLanguage.LanguageTag; lines=$lines} | ConvertTo-Json -Compress -Depth 5
    $image.Dispose()
    $inputStream.Dispose()
    $memory.Dispose()
}
)OCR";
#endif

Array ocr(Context &ctx,const Source &s,const Json &a,const QVector<qint64> &times) {
    const auto language=a["language"].toString();
    static const QRegularExpression validTag("^[A-Za-z]{2,3}(?:-[A-Za-z0-9]{2,8}){0,3}$");
    if (!language.isEmpty() && !validTag.match(language).hasMatch())
        fail("INVALID_LANGUAGE","请提供 OCR 语言标签，如 zh-Hans-CN 或 en-US");
    if (ctx.dry) return {};
#ifndef Q_OS_WIN
    Q_UNUSED(s);Q_UNUSED(times);
    fail("MISSING_TOOL","屏幕文字识别需要 Windows OCR");
#else
    wchar_t systemDir[MAX_PATH]{};
    const auto len=GetSystemDirectoryW(systemDir,MAX_PATH);
    if (!len || len>=MAX_PATH) fail("MISSING_TOOL","无法定位系统 OCR 组件");
    const auto host=QDir(QString::fromWCharArray(systemDir)).filePath("WindowsPowerShell/v1.0/powershell.exe");
    if (!QFile::exists(host)) fail("MISSING_TOOL","Windows OCR 需要系统 Windows PowerShell");
    QTemporaryFile temp;
    if (!temp.open()) fail("IO_ERROR",temp.errorString());
    QDataStream data(&temp);
    data.setByteOrder(QDataStream::LittleEndian);
    data<<quint32(language.size());
    data.writeRawData(language.toLatin1().constData(),language.size());
    data<<quint32(times.size());
    // One encoded PNG at a time, bounded even on noisy frames.
    for (int i=0;i<times.size();++i) {
        ctx.progress(60*i/int(times.size()),"采样画面供本机识别");
        auto img=frameAt(ctx,s.media,times[i],qBound(720,qMax(s.media.width,s.media.height),1600));
        QBuffer buffer;
        buffer.open(QIODevice::WriteOnly);
        if (!img.save(&buffer,"PNG")) fail("WRITE_FAILED","无法生成 OCR 临时帧");
        data<<buffer.data();
        if (data.status()!=QDataStream::Ok) fail("WRITE_FAILED","无法写入 OCR 临时帧");
    }
    if (!temp.flush()) fail("WRITE_FAILED",temp.errorString());
    temp.close();
    QByteArray buffer;
    Array frames;
    try {
        stream(ctx,host,{"-NoLogo","-NoProfile","-NonInteractive","-Command",QString::fromLatin1(recognize)},
               [&](const QByteArray &chunk){
            buffer+=chunk;
            if (buffer.size()>1024*1024) fail("TOO_LARGE","OCR 输出过大");
            while (true) {
                const auto end=buffer.indexOf('\n');
                if (end<0) break;
                auto line=buffer.left(end).trimmed();buffer.remove(0,end+1);
                if (line.isEmpty()) continue;
                if (frames.size()>=times.size()) fail("OCR_FAILED","OCR 响应帧数错误");
                Json row=parseObject(line);
                row["time"]=times.at(frames.size());
                frames.append(row);
                ctx.progress(60+40*frames.size()/times.size(),"识别屏幕文字");
            }
        },temp.fileName());
    } catch (const Error &e) {
        if (e.code=="ANALYSIS_FAILED")
            fail("OCR_FAILED","请确认 Windows OCR 语言包已安装。"+e.message);
        throw;
    }
    if (frames.size()!=times.size()) fail("OCR_FAILED","未收到全部 OCR 结果");
    return frames;
#endif
}

QString canonical(QString text) {
    static const QRegularExpression space("\\s+");
    return text.normalized(QString::NormalizationForm_KC).toCaseFolded().remove(space);
}

Json readText(Context &ctx,const Json &a) {
    const bool search=a["action"]=="media.search",privacy=a["action"]=="media.privacy";
    const auto query=canonical(a["query"].toString());
    if (search && query.isEmpty()) fail("INVALID_ARGUMENT","检索词不能为空");
    Array matches;
    const bool subtitles=search && a["scope"]=="captions";
    if (subtitles) {
        if (a.contains("file") || a.contains("id") || a.contains("times") || a.contains("language") || a.contains("count"))
            fail("INVALID_ARGUMENT","字幕检索使用工程时间，无需指定素材或采样参数");
        const auto start=a["start"].toInteger(),end=a["end"].toInteger(ctx.p.duration());
        if (start>=end || end>ctx.p.duration()) fail("INVALID_RANGE","字幕检索时间区间无效");
        for (const auto &item:ctx.p.subtitleRows(-1)) {
            const auto &clip=ctx.p.clips.at(item.second);
            if (item.first<end && item.first+clip.duration()>start && canonical(clip.caption).contains(query))
                matches.append(Json{{"start",item.first},{"end",item.first+clip.duration()},
                    {"id",clip.id},{"text",clip.caption},{"track",trackName(ctx.p,clip.track)}});
        }
        return {{"scope","captions"},{"matches",matches},{"count",matches.size()}};
    }
    const auto s=source(ctx,a);
    const auto times=timesFor(s,a,a["count"].toInt(8));
    if (times.size()>32) fail("TOO_LARGE","OCR 单次最多识别 32 帧");
    const auto frames=ocr(ctx,s,a,times);
    if (ctx.dry) return {{"deferred",true},{"count",times.size()}};
    if (!search && !privacy) return {{"frames",frames},{"count",frames.size()}};
    static const QRegularExpression email("[a-z0-9._%+-]+@[a-z0-9.-]+\\.[a-z]{2,}");
    static const QRegularExpression number("(?:[0-9][-().]*){7,}");
    const auto term=canonical(a["keyword"].toString());
    for (const auto &f:frames) {
        const auto row=f.toObject();
        for (const auto &line:row["lines"].toArray()) {
            auto box=line.toObject();
            const auto text=canonical(box["text"].toString());
            if (search) {
                if (!text.contains(query)) continue;
            } else {
                QString reason;
                if (email.match(text).hasMatch()) reason="email";
                else if (number.match(text).hasMatch()) reason="number";
                else if (!term.isEmpty() && text.contains(term)) reason="keyword";
                if (reason.isEmpty()) continue;
                box.remove("text");box["reason"]=reason;
            }
            box["time"]=row["time"];matches.append(box);
        }
    }
    return {{"scope","ocr"},{"reviewRequired",privacy},{"matches",matches},{"count",matches.size()},
            {"unit","normalized"},{"samples",frames.size()}};
}

Json chapters(Context &ctx,const Json &a) {
    const auto s=source(ctx,a,true);
    const auto embedded=streams(ctx,s)["chapters"].toArray();
    const auto mode=a["mode"].toString("auto");
    if (mode=="embedded" || (mode=="auto" && !embedded.isEmpty()))
        return {{"source","embedded"},{"chapters",embedded},{"count",embedded.size()}};
    if (s.media.kind==MediaKind::Audio) fail("NO_VIDEO","音频没有内置章节，请用 mode=embedded 读取现有章节");
    if (ctx.dry) return {{"deferred",true}};
    const auto interval=a["minDurationMs"].toInteger(30000);
    const auto cuts=scenes(ctx,s,a,50);
    QVector<qint64> starts{s.start};
    const bool useText=a["ocr"].toBool();
    const int maxChapters=useText?32:256;
    for (const auto &cut:cuts) {
        if (cut.time-starts.last()<interval || s.end-cut.time<interval) continue;
        if (starts.size()>=maxChapters) fail("TOO_LARGE","章节过多，请提高 minDurationMs 或缩短区间");
        starts<<cut.time;
    }
    starts<<s.end;
    QVector<qint64> times;
    for (int i=1;i<starts.size();++i) times<<qMin(starts[i-1]+800,(starts[i-1]+starts[i])/2);
    const auto labels=useText?ocr(ctx,s,a,times):Array{};
    Array result;
    for (int i=0;i<times.size();++i) {
        QString title=QString("章节 %1").arg(i+1);
        double largest=0;
        if (useText) {
            for (const auto &v:labels[i].toObject()["lines"].toArray()) {
                const auto line=v.toObject();
                const auto height=line["height"].toDouble();
                if (height<=largest || line["text"].toString().trimmed().isEmpty()) continue;
                largest=height;title=line["text"].toString().simplified().left(100);
            }
        }
        result.append(Json{{"start",starts[i]},{"end",starts[i+1]},{"time",times[i]},{"title",title}});
    }
    return {{"source","scenes"},{"chapters",result},{"count",result.size()}};
}
struct Peak {
    qint64 start,end;
    double rms=0,score=0;
    Json row;
};

Json highlights(Context &ctx,const Json &a) {
    const auto s=source(ctx,a,true);
    if (s.media.kind==MediaKind::Image) fail("INVALID_MEDIA","高光分析需要视频或音频");
    const auto window=a["windowMs"].toInteger(5000);
    const auto maxCount=a["count"].toInt(5);
    const bool visual=s.media.kind!=MediaKind::Audio;
    const bool audio=s.media.hasAudio;
    if (!visual && !audio) fail("INVALID_MEDIA","素材中没有可分析的音视频流");
    // Select at most 64 disjoint windows distributed across the entire range.
    const auto windows=qMax<qint64>(1,s.duration()/window);
    const auto used=int(qMin<qint64>(64,windows));
    QVector<Peak> peaks;
    for (int i=0;i<used;++i) {
        const auto slot=(2*i+1)*windows/(2*used);
        const auto start=s.start+(s.duration()*slot/windows);
        const auto end=s.start+(s.duration()*(slot+1)/windows);
        peaks.append({start,end,0,0,{}});
    }
    if (ctx.dry) return {{"deferred",true},{"samples",used}};
    if (audio) {
        // Consume PCM online. Sample-aligned RMS uses constant memory even on
        // long recordings, and avoids one FFmpeg process per audio window.
        qint64 sample=0,total=0;
        int slot=0,low=-1;
        auto close=[&] {
            if (total) peaks[slot].rms=std::sqrt(peaks[slot].rms/total);
            ++slot;total=0;
        };
        stream(ctx,ffmpeg(),{"-nostdin","-v","error","-protocol_whitelist","file,pipe",
               "-ss",seconds(s.start),"-t",seconds(s.duration()),"-i",s.media.path,
               "-map","0:a:0","-vn","-sn","-dn","-ar","8000","-ac","1","-f","s16le","pipe:1"},
               [&](const QByteArray &chunk){
            for (const uchar b:chunk) {
                if (low<0) {low=b;continue;}
                const auto v=qint16(low|(int(b)<<8))/32768.;
                low=-1;
                const auto ms=s.start+sample++/8;
                while (slot<used && ms>=peaks[slot].end) close();
                if (slot<used && ms>=peaks[slot].start) {peaks[slot].rms+=v*v;++total;}
            }
            ctx.progress(int(qMin<qint64>(40,5*sample/s.duration())),"分析片段音量");
        });
        if (slot<used) close();
    }
    for (int i=0;i<used;++i) {
        auto &p=peaks[i];
        double contrast=0,motion=0,exposure=0;
        if (visual) {
            const auto length=p.end-p.start;
            const auto first=frameAt(ctx,s.media,p.start+length/4,192).convertToFormat(QImage::Format_Grayscale8);
            const auto next=frameAt(ctx,s.media,p.start+3*length/4,192).convertToFormat(QImage::Format_Grayscale8);
            double sum=0,square=0,delta=0;
            const int pixels=first.width()*first.height();
            for (int y=0;y<first.height();++y) {
                const auto a=first.constScanLine(y),b=next.constScanLine(y);
                for (int x=0;x<first.width();++x) {
                    sum+=a[x];square+=a[x]*a[x];delta+=qAbs(a[x]-b[x]);
                }
            }
            const auto mean=sum/pixels;
            contrast=qMin(1.,std::sqrt(qMax(0.,square/pixels-mean*mean))/64);
            motion=qMin(1.,delta/pixels/48.);
            exposure=qMax(0.,1.-std::abs(mean-127.5)/127.5);
        }
        const double loud=qBound(0.,(20*std::log10(qMax(.00001,p.rms))+55.)/45.,1.);
        const double picture=.4*contrast+.4*motion+.2*exposure;
        p.score=100*(!visual?loud:!audio?picture:.7*picture+.3*loud);
        p.row={{"start",p.start},{"end",p.end},{"time",(p.start+p.end)/2},{"score",qRound(p.score*10)/10.}};
        if (visual) {p.row["contrast"]=contrast;p.row["motion"]=motion;p.row["exposure"]=exposure;}
        if (audio) p.row["rmsDbfs"]=qRound(200*std::log10(qMax(.00001,p.rms)))/10.;
        ctx.progress(40+60*(i+1)/used,"分析精彩片段");
    }
    std::stable_sort(peaks.begin(),peaks.end(),[](const Peak &a,const Peak &b){return a.score>b.score;});
    Array result;
    for (const auto &p:peaks) if (result.size()<maxCount) result.append(p.row);
    return {{"highlights",result},{"count",result.size()},{"samples",used},{"reviewRequired",true}};
}
} // namespace

void registerInsights(Registry &r) {
    const Fields range{{"file","string"},{"id","string"},{"start","int[0,604800000]"},{"end","int[1,604800000]"}};
    auto sample=range;
    sample.insert(Fields{{"times","array"},{"count","int[1,32]"},{"language","string"}});
    r.add("media.ocr","用本地 Windows OCR 读取屏幕文字。默认均匀采样 8 帧，也可传 times。返回每行文字、原片毫秒及相对原图左上角的归一化坐标。可指定系统已装语言标签。",sample,readText,false);
    auto search=sample;
    search.insert("query","string!");search.insert("scope","enum(ocr|captions)");
    r.add("media.search","不区分大小写及空格，按 query 检索 OCR 行。scope=captions 检索当前工程的可见字幕并返回时间线区间，无需素材参数。",search,readText,false);
    sample.insert("keyword","string");
    r.add("media.privacy","本地 OCR 检查邮箱、7 位以上数字或指定关键词，返回需复核的原始画面行框，不回显敏感内容。采样存在漏检，不能代替逐帧复核。",sample,readText,false);
    auto chaptersSpec=range;
    chaptersSpec.insert(Fields{{"mode","enum(auto|embedded|scene)"},{"threshold","number[0.01,100]"},
        {"minDurationMs","int[1,604800000]"},{"ocr","bool"},{"language","string"}});
    r.add("media.chapters","优先读取内置章节，缺失时按镜头分章，默认间隔至少 30 秒。ocr=true 从章首画面读取标题，最多 32 章。",chaptersSpec,chapters,false);
    auto rank=range;
    rank.insert(Fields{{"windowMs","int[250,600000]"},{"count","int[1,64]"}});
    r.add("media.highlights","按画面对比度、帧差、曝光及首路音频 RMS 给片段打 0–100 分。默认约 5 秒一段，最多抽样 64 段，返回前 5 段供复核。",rank,highlights,false);
}
}
