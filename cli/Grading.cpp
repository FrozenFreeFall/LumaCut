#include "Cli.h"
#include "Grading.h"
#include "GradingKernel.h"
#include <QFileInfo>

namespace cli {
namespace {
QJsonObject grade(Context &ctx,const QJsonObject &a) {
    const auto id=a["id"].toString();
    auto &c=ctx.p.clips[clipIndex(ctx.p,id)];
    if (ctx.p.tracks.at(c.track).locked) fail("TRACK_LOCKED","轨道已锁定");
    if (c.isAudio() || (c.isText() && !c.fx.value("adjustment").toBool()))
        fail("NO_VIDEO","请指定画面片段或调整层");
    if (a["reset"].toBool()) {c.fx.remove("grade");c.fx.remove("motionBlur");}
    auto settings=QJsonObject::fromVariantMap(c.fx.value("grade").toMap());
    for (auto i=a.begin();i!=a.end();++i) {
        if (i.key()=="id" || i.key()=="action" || i.key()=="reset" || i.key()=="motionBlur") continue;
        if (i.value().isArray() && i.value().toArray().isEmpty()) settings.remove(i.key());
        else settings[i.key()]=i.value();
    }
    grading::Grade look;
    const auto err=look.read(settings);
    if (!err.isEmpty()) fail("INVALID_GRADE",err);
    settings=look.write();
    if (settings.isEmpty()) c.fx.remove("grade");
    else c.fx["grade"]=settings.toVariantMap();
    if (a.contains("motionBlur")) {
        const int frames=a["motionBlur"].toInt();
        if (frames<2) c.fx.remove("motionBlur");
        else c.fx["motionBlur"]=frames;
    }
    return {{"id",id},{"grade",settings},{"motionBlur",c.fx.value("motionBlur").toInt()}};
}

QJsonObject scopes(Context &ctx,const QJsonObject &a) {
    const auto mode=a["mode"].toString("waveform");
    const auto at=a["time"].toInteger();
    if (at>=ctx.p.duration()) fail("INVALID_RANGE","请指定工程时间线内的时间");
    const auto path=a["output"].toString();
    if (a.contains("output") && QFileInfo(path).suffix().toLower()!="png")
        fail("INVALID_FORMAT","示波器图像请使用 PNG");
    const auto dest=path.isEmpty()?QString():ctx.stage(path);
    QJsonObject result{{"time",at},{"mode",mode}};
    if (!path.isEmpty()) result["output"]=absolute(path);
    if (ctx.dry) {result["deferred"]=true;return result;}
    ctx.progress(10,"渲染示波器采样帧");
    QString error;
    const auto image=grading::frame(ctx.p,at,error,ctx.cancelled);
    if (ctx.cancelled && ctx.cancelled()) fail("CANCELLED","示波器采样已取消");
    if (image.isNull()) fail("RENDER_FAILED",error);
    ctx.progress(90,"计算示波器");
    const auto graph=grading::scope(image,mode);
    result["stats"]=graph.stats;
    if (!dest.isEmpty() && !graph.chart.save(dest,"PNG")) fail("WRITE_FAILED","无法写入示波器图像");
    return result;
}
}
void registerGrading(Registry &r) {
    r.add("color.grade","按片段 id 增量调色。master/red/green/blue 为 [[0,0],[1,1]] 格式，shadows/midtones/highlights 为 ±1 的 RGB 三元组。hsl 为含 center、width、hue、saturation、lightness 的对象数组。空数组移除此项，reset 清除本命令的调色，motionBlur 为混合帧数。",
        {{"id","string!"},{"reset","bool"},{"master","array"},{"red","array"},{"green","array"},{"blue","array"},
         {"shadows","array"},{"midtones","array"},{"highlights","array"},{"hsl","array"},{"strength","number[0,1]"},{"motionBlur","int[0,16]"}},grade);
    r.add("color.scopes","从已合成的时间线渲染指定毫秒的采样画面，返回亮度统计，可将 Rec.709 亮度波形、RGB 直方图或矢量图写入 PNG。",
        {{"time","int[0,604800000]"},{"mode","enum(waveform|histogram|vectorscope)"},{"output","string"}},scopes,false);
}
}
