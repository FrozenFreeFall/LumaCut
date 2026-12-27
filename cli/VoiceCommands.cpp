#include "Cli.h"
#include "VoiceTools.h"
#include "PaperEdit.h"
#include <QFileInfo>
#include <algorithm>
#include <utility>

namespace cli {
namespace {
using namespace VoiceTools;
using J=QJsonObject;
using A=QJsonArray;
void require(bool ok,const QString &message) {if (!ok) fail("INVALID_ARGUMENT",message);}
QString wav(Context &ctx,const J &a) {
    const auto path=absolute(a["output"].toString());
    require(QFileInfo(path).suffix().compare("wav",Qt::CaseInsensitive)==0,"output 须为新的 WAV 文件路径");
    return ctx.stage(path);
}
Progress advance(Context &ctx) {
    return [&ctx](int done){
        if (ctx.progress) ctx.progress(done,"处理声音");
        return !ctx.cancelled || !ctx.cancelled();
    };
}
[[noreturn]] void failed(Context &ctx,const QString &message) {
    if (ctx.cancelled && ctx.cancelled()) fail("CANCELLED","已取消音频处理");
    fail("AUDIO_FAILED",message);
}
J speech(Context &ctx,const J &a) {
    QString error;
    const bool recorded=a.contains("clips");
    const auto installed=recorded?QVector<Voice>{}:voices(error);
    if (!error.isEmpty()) failed(ctx,error);
    if (a["action"]=="voice.list") {
        A list;
        for (const auto &v:installed) list.append(J{{"id",v.id},{"name",v.name},{"language",v.language}});
        return {{"voices",list},{"count",list.size()}};
    }
    QVector<Clip> recordings;
    QString id;
    if (recorded) {
        require(!a.contains("voice") && !a.contains("rate"),"使用现有配音片段时不支持 voice 或 rate");
        for (const auto &v:a["clips"].toArray()) {
            const auto &c=ctx.p.clips.at(clipIndex(ctx.p,v.toString()));
            require(c.media.hasAudio && !c.freeze && c.duration()<=1800000 && c.outMs-c.inMs<=1800000,
                    "每段配音须为 30 分钟内的有声片段");
            recordings<<c;
        }
        require(!recordings.isEmpty(),"clips 不得为空");
    } else {
        if (installed.isEmpty()) fail("VOICE_UNAVAILABLE","请在 Windows 中安装可用的 SAPI 桌面语音包");
        id=a["voice"].toString(installed.first().id);
        require(std::any_of(installed.cbegin(),installed.cend(),[&](const Voice &v){return id==v.id;}),
                "音色不存在，请使用 voice.list 返回的 id");
    }
    const auto path=wav(ctx,a);
    const bool align=a["action"]=="voice.dub";
    QVector<Clip> lines;
    if (align) {
        const int lane=trackIndex(ctx.p,a["track"].toString("T1"));
        require(ctx.p.trackKind(lane)==1,"配音需要文字轨");
        if (ctx.dry && lane==3 && ctx.pendingRecognition) return {{"deferred",true}};
        qint64 cursor=0;
        for (const auto &r:ctx.p.subtitleRows(lane)) {
            const auto &c=ctx.p.clips.at(r.second);
            if (!PaperEdit::isCue(c)) continue;
            require(c.startMs>=cursor,"配音字幕不可重叠，请先校对字幕时间");
            cursor=c.startMs+c.duration();
            require(cursor<=125000000,"配音时间线最长约 34 小时");
            lines<<c;
        }
    } else {
        Clip c;
        c.caption=a["text"].toString();
        lines<<c;
    }
    require(!lines.isEmpty(),"所选文字轨没有可配音的字幕");
    for (const auto &c:std::as_const(lines))
        require(c.caption.size()<=4096 && !c.caption.contains(QChar::Null),"单句最长 4096 个字符，不可含空字符");
    J result{{"voice",id},{"count",lines.size()},{"output",absolute(a["output"].toString())}};
    if (recorded) {
        require(recordings.size()==lines.size(),"clips 数组长度必须与字幕条数一致");
        result.remove("voice");result["clips"]=a["clips"];
    }
    if (align) result["durationMs"]=lines.last().startMs+lines.last().duration();
    if (!ctx.dry) {
        const auto duration=synthesize(lines,path,id,a["rate"].toInt(),align,error,advance(ctx),recordings);
        if (duration<0) failed(ctx,error);
        result["durationMs"]=duration;
    } else result["dryRun"]=true;
    return result;
}
J sound(Context &ctx,const J &a) {
    const auto &c=ctx.p.clips.at(clipIndex(ctx.p,a["id"].toString()));
    require(c.media.hasAudio && !c.freeze,"请选择有声音的音视频片段");
    const bool measure=a["action"]=="audio.measure";
    const auto dest=measure?QString():wav(ctx,a);
    Processing options;
    if (a["action"]=="audio.separate") options.channel=a["channel"].toString("center");
    options.enhance=a["enhance"].toBool();
    options.denoise=a["denoise"].toBool();
    options.normalize=a["normalize"].toBool(a.contains("lufs") || a.contains("peak"));
    options.lufs=a["lufs"].toDouble(-16);
    options.peak=a["peak"].toDouble(-1.5);
    require(options.normalize || (!a.contains("lufs") && !a.contains("peak")),"指定响度目标时不能关闭 normalize");
    J result{{"id",c.id},{"durationMs",c.duration()}};
    if (!measure) result["output"]=absolute(a["output"].toString());
    if (options.normalize) {
        result["targetLufs"]=options.lufs;
        result["targetPeakDbtp"]=options.peak;
    }
    if (!options.channel.isEmpty()) result["channel"]=options.channel;
    if (!measure && ctx.dry) {result["dryRun"]=true;return result;}
    Loudness levels;
    QString error;
    if (!process(c,dest,options,levels,error,advance(ctx))) failed(ctx,error);
    if (measure || options.normalize) {
        result["inputLufs"]=levels.integrated;
        result["inputPeakDbtp"]=levels.truePeak;
        result["inputRangeLu"]=levels.range;
    }
    return result;
}
}

void registerCueReview(Registry &r);
void registerVoiceTools(Registry &r) {
    registerCueReview(r);
    r.add("voice.list","列出 Windows 本地 SAPI 音色及语言。未安装时返回空列表。",{},speech,false);
    Fields fields{{"voice","string"},{"rate","int[-10,10]"},{"output","string!"}};
    auto say=fields;
    say["text"]="string!";
    fields["track"]="string";fields["clips"]="array";
    r.add("voice.speak","将纯文本用本机音色合成为 16 kHz 单声道 WAV，voice 使用 voice.list 的 id，默认第一个音色。",say,speech,false);
    r.add("voice.dub","按字幕合成单声道 WAV，默认 T1，保留首尾时间。可传 clips 片段 ID 数组逐句匹配现有配音，替代 SAPI。超长句自动加速（最多 4 倍），不支持重叠的字幕。",fields,speech,false);
    r.add("audio.measure","测量时间线片段所选源音流的综合响度 LUFS、真峰值 dBTP、响度范围 LU，不含轨道混音。",{{"id","string!"}},sound,false);
    r.add("audio.process","将片段源音流处理为 48 kHz 24-bit WAV。enhance 人声增强，denoise 降噪，normalize 双遍响度标准化（默认 -16 LUFS，-1.5 dBTP）。",
          {{"id","string!"},{"output","string!"},{"enhance","bool"},{"denoise","bool"},{"normalize","bool"},
           {"lufs","number[-70,-5]"},{"peak","number[-9,0]"}},sound,false);
    r.add("audio.separate","对双声道源音流做中侧分离。center 取两声道平均（常包含人声），side 取差分（抑制中置）。输出单声道 WAV，无法独立识别人声。",
          {{"id","string!"},{"output","string!"},{"channel","enum(center|side)"}},sound,false);
}
} // namespace cli
