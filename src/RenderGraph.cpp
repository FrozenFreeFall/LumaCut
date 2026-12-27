#include "RenderGraph.h"
#include "CaptionLayout.h"
#include "GradingKernel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPainter>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
QString n(double value) { return QString::number(value, 'g', 13); }
QString seconds(double ms) { return QString::number(ms / 1000., 'f', 6); }
QString rgb(const QString &color) { return "0x" + QColor(color).name().mid(1); }

struct Span {
    const Clip *clip = nullptr;
    qint64 start = 0, end = 0, hold = 0, crossIn = 0, crossOut = 0;
};

QVector<Span> spans(const Project &project)
{
    QVector<Span> result;
    qint64 main = 0;
    int previous = -1;
    for (const auto &clip : project.clips) {
        const auto start = clip.track ? clip.startMs : main;
        if (!clip.track) {
            // A dynamic dissolve consumes the outgoing shot's unused handle,
            // without slipping either shot or moving downstream subtitles.
            if (previous >= 0 && !clip.transition.isEmpty() && clip.transition != "fade") {
                auto &prev=result[previous];
                const auto length=qMin<qint64>(clip.transitionMs, clip.duration());
                const auto &out=*prev.clip;
                if (clip.transition=="cross") {
                    const auto handle=out.reverse?out.inMs:out.media.durationMs-out.outMs;
                    prev.crossOut=(out.isImage()||out.freeze)?length:
                        qBound<qint64>(0,qRound64(handle/out.speed),length);
                    prev.end+=prev.crossOut;
                    prev.hold=length-prev.crossOut;
                } else prev.hold=length;
            }
            previous = int(result.size());
            main += clip.duration();
        }
        result.append({&clip, start, start + clip.duration(), 0,
            clip.transition=="cross"?qMin<qint64>(clip.transitionMs,clip.duration()):0,0});
    }
    std::stable_sort(result.begin(), result.end(), [&](const Span &a, const Span &b) {
        return project.tracks.at(a.clip->track).order < project.tracks.at(b.clip->track).order;
    });
    return result;
}

// Interpolation as a sum of clamped ramps avoids deep expression
// nesting. Time variables are local to each filter, including partial exports.
QString curve(const Clip &clip, double Keyframe::*field, const QString &t)
{
    Keyframe a = clip.at(0);
    QString expr = n(a.*field);
    for (const auto &b : clip.keys) {
        const double delta = b.*field - a.*field;
        if (delta && b.ms > a.ms) {
            const auto f="clip((" + t + "-" + seconds(a.ms) + ")/" + seconds(b.ms-a.ms) + ",0,1)";
            auto ramp=f;
            if (b.easing=="in") ramp="pow("+f+",2)";
            if (b.easing=="out") ramp="(1-pow(1-"+f+",2))";
            if (b.easing=="inout") ramp="(pow("+f+",2)*(3-2*"+f+"))";
            if (b.easing=="hold") ramp="gte("+f+",1)";
            if (b.easing=="bounce") ramp="clip("+f+"+2*"+f+"*(1-"+f+")*(2*"+f+"-0.6),0,1)";
            if (b.easing.startsWith("cubic:")) {
                const auto y1=n(qBound(-1.,b.easing.section(':',1,1).toDouble(),2.));
                const auto y2=n(qBound(-1.,b.easing.section(':',2,2).toDouble(),2.));
                ramp="clip(3*pow(1-"+f+",2)*"+f+"*"+y1+"+3*(1-"+f+")*pow("+f+",2)*"+y2+"+pow("+f+",3),0,1)";
            }
            expr+="+("+n(delta)+")*"+ramp;
        }
        a = b;
    }
    return expr;
}

QString ramp(const QString &time, qint64 durationMs)
{
    return "clip((" + time + ")/" + seconds(qMax<qint64>(1, durationMs)) + ",0,1)";
}

double param(const QVariantMap &fx,const QString &key,double low,double high,double fallback=0) {
    const double v=fx.value(key,fallback).toDouble();
    return std::isfinite(v)?qBound(low,v,high):fallback;
}

// Coordinates are relative to the cropped, fitted source. Track data is
// indexed in source milliseconds so cuts and speed changes retain alignment.
QString centreExpression(const Clip &c,qint64 local,int axis)
{
        const QString key=axis==1?"regionX":"regionY";
        const double base=param(c.fx,key,0,1,.5);
        if (!c.fx.value("region").toBool()) return QString("0.5");
        const auto path=c.fx.value("tracking").toList();
        if(path.isEmpty()) return n(base);
        const double at=c.reverse?c.outMs-local*c.speed:c.inMs+local*c.speed;
        const QString time="("+n(at)+"+"+n((c.reverse?-1.:1.)*1000*c.speed)+"*T)";
        double last=0,prev=base;
        QString result=n(base);
        for (int i=0;i<qMin<qsizetype>(path.size(),256);++i) {
            const auto point=path.at(i).toList();
            if (point.size()!=3) continue;
            const double ms=point[0].toLongLong();
            const auto value=qBound(0.,point[axis].toDouble(),1.);
            if(!i) result=n(value);
            else if(ms>last && value!=prev)
                result+="+("+n(value-prev)+")*clip(("+time+"-"+n(last)+")/"+n(ms-last)+",0,1)";
            prev=value;last=ms;
        }
        return "("+result+")";
}

QString maskExpression(const Clip &c, qint64 local, bool mosaic=false)
{
    if (c.mask.isEmpty() && !mosaic) return "1";
    const bool region=c.fx.value("region").toBool();
    const QString shape=mosaic ? c.fx.value("shape").toString():c.mask;
    auto x=centreExpression(c,local,1), y=centreExpression(c,local,2);
    auto w=n(param(c.fx,"regionW",.005,1,.35));
    auto h=n(param(c.fx,"regionH",.005,1,.35));
    const auto dx="((X/W-"+x+")*2/"+w+")", dy="((Y/H-"+y+")*2/"+h+")";
    QString distance;
    if (shape == "circle") distance = region ? "1-hypot("+dx+","+dy+")":"1-hypot(2*X-W,2*Y-H)/min(W,H)";
    else if (shape == "linear") distance = region?"-"+dy:"1-2*Y/H";
    else distance=region?"1-max(abs("+dx+"),abs("+dy+"))":"0.8-max(abs(2*X/W-1),abs(2*Y/H-1))";
    const auto alpha="clip((" + distance + ")/" + n(qMax(0.0001, c.feather)) + ",0,1)";
    return c.fx.value("maskInvert").toBool()?"(1-"+alpha+")":alpha;
}

QString audioChain(const Clip &c, const Track &track,const Span &span,qint64 local, qint64 delay, qint64 samples)
{
    QString chain = "aresample=48000:async=1:first_pts=0,aformat=sample_fmts=fltp:channel_layouts=stereo";
    if (c.reverse) chain += ",areverse,asetpts=N/SR/TB";
    double speed = c.speed;
    while (speed < .5) { chain += ",atempo=0.5"; speed *= 2; }
    while (speed > 2) { chain += ",atempo=2"; speed /= 2; }
    if (speed != 1.) chain += ",atempo=" + n(speed);
    if (c.denoise) chain += ",afftdn=nr=12:nf=-35";
    const auto voice=c.fx.value("voiceFx").toString();
    if(voice=="phone") chain+=",highpass=f=300,lowpass=f=3400";
    if(voice=="echo") chain+=",aecho=0.8:0.8:320:0.4";
    if(voice=="room") chain+=",aecho=0.8:0.75:37|63|119|181:0.32|0.22|0.15|0.1";
    if(voice=="robot") chain+=",tremolo=f=19:d=0.88";
    const double pitch=param(c.fx,"pitch",-12,12);
    if (pitch) {
        const auto rate=qRound(48000*std::pow(2.,pitch/12.));
        chain+=",asetrate="+n(rate)+",aresample=48000,atempo="+n(48000./rate);
    }
    for (auto const &band: {qMakePair("bass",120),qMakePair("middle",1100),qMakePair("treble",8000)}) {
        auto gain=param(c.fx,band.first,-18,18);
        if(gain) chain+=",equalizer=f="+n(band.second)+":t=o:w=1.5:g="+n(gain);
    }
    if (c.fx.value("compressor").toBool()) chain+=",acompressor=threshold=0.125:ratio=3:attack=12:release=180:makeup=1.7";
    if (c.normalize) chain += ",loudnorm=I=-16:LRA=11:TP=-1.5,aresample=48000";
    const auto pan=qBound(-1.,param(c.fx,"pan",-1,1)+param(track.fx,"pan",-1,1),1.);
    if(pan) chain+=",pan=stereo|c0="+n(qMin(1.,1-pan))+"*c0|c1="+n(qMin(1.,1+pan))+"*c1";
    const QString time = "(t+" + seconds(local) + ")";
    QString gain = "(" + curve(c, &Keyframe::volume, time) + ")";
    if (c.fadeInMs > 0) gain += "*" + ramp(time, c.fadeInMs);
    if (c.fadeOutMs > 0) gain += "*" + ramp(seconds(c.duration()) + "-" + time, c.fadeOutMs);
    if(span.crossIn) gain+="*"+ramp(time,span.crossIn);
    if(span.crossOut) gain+="*"+ramp(seconds(c.duration()+span.crossOut)+"-"+time,span.crossOut);
    gain+="*"+n(param(track.fx,"gain",0,4,1));
    chain += ",asetpts=N/SR/TB,volume='" + gain + "':eval=frame";
    if(c.fx.value("limiter").toBool()) chain+=",alimiter=limit=0.89:level=0:latency=1";
    chain+=",apad,atrim=end_sample=" + n(samples);
    if (delay) chain += ",adelay=" + n(delay) + "S:all=1";
    return chain;
}

struct Graph {
    const Project &project;
    const ExportOptions &o;
    const QDir folder;
    QStringList &args;
    QString &error;
    QStringList lines, voices, ducked, normal;
    int inputs = 0, labels = 0;
    QString canvas;

    QString label() { return "[l" + n(++labels) + "]"; }
    QString filter(const QString &source, const QString &filters) {
        const QString out = label();
        lines << source + filters + out;
        return out;
    }
    QString input(const QString &path, const QStringList &options = {}) {
        args << "-threads" << "2" << "-protocol_whitelist" << "file,pipe" << options << "-i" << path;
        return "[" + n(inputs++) + ":";
    }
    QString image(const Clip &clip) {
        const QString name = "title" + n(inputs) + ".png";
        const QImage bitmap = captionImage(clip, {o.width, o.height});
        if (bitmap.isNull() || !bitmap.save(folder.filePath(name)))
            error = "无法写入字幕图层，请检查文本和磁盘空间。";
        return input(name, {"-framerate", ffmpegRate(o.fps)}) + "V:0]";
    }
    QString highlight(const QString &base, const Clip &clip, const QString &timing, qint64 local)
    {
        const QFontMetricsF fm(captionFont(clip, {o.width, o.height}));
        const auto rows = captionLines(clip.caption, fm, o.width);
        const int skip = qMax(0, (int(rows.size()) - int(o.height / fm.lineSpacing()) - 2) / 2);
        // Only one scanline per visible text line. Each value gives the
        // ordinal of a character, measured using the same font as captionImage.
        // FFmpeg evaluates time on this small map before scaling it vertically.
        QImage order(o.width, int(rows.size()) - 2 * skip, QImage::Format_Grayscale16);
        if (order.isNull()) {
            error = "无法创建字幕高亮图层。";
            return base;
        }
        int glyphs = 0;
        for (int line = 0; line < rows.size(); ++line) {
            const auto &text = rows.at(line);
            const double left = (o.width - fm.horizontalAdvance(text)) * .5;
            const bool rtl = text.isRightToLeft();
            auto *row = line >= skip && line < skip + order.height()
                      ? reinterpret_cast<quint16 *>(order.scanLine(line - skip)) : nullptr;
            QTextBoundaryFinder chars(QTextBoundaryFinder::Grapheme, text);
            int x = 0;
            qsizetype start = 0;
            for (auto end = chars.toNextBoundary(); end >= 0; end = chars.toNextBoundary()) {
                if (row) {
                    const int right = qBound(x, qRound(left + fm.horizontalAdvance(text, int(end))), o.width);
                    std::fill(row + x, row + right, quint16(glyphs));
                    x = right;
                }
                if (!text.mid(start, end - start).trimmed().isEmpty()) ++glyphs;
                start = end;
            }
            if (row) {
                std::fill(row + x, row + o.width, quint16(qMax(0, glyphs - 1)));
                if (rtl) std::reverse(row, row + o.width);
            }
        }
        const auto glyphMs=clip.fx.value("glyphMs").toList();
        const bool timed=!glyphMs.isEmpty() && glyphMs.size()==glyphs;
        if (timed) {
            for(int y=0;y<order.height();++y) {
                auto *row=reinterpret_cast<quint16 *>(order.scanLine(y));
                for(int x=0;x<order.width();++x) {
                    const double fraction=glyphMs.at(qMin(int(row[x]),glyphs-1)).toDouble()/clip.duration();
                    row[x]=quint16(qRound(65535*qBound(0.,fraction,1.)));
                }
            }
        }
        const bool reveal=clip.animation=="typewriter";
        Clip lit = clip;
        const QColor ink(clip.textColor);
        lit.textColor = ink.red() > 185 && ink.green() > 160 && ink.blue() < 140 ? "#48f5dc" : "#ffdb47";
        const auto gold = reveal ? base : image(lit);
        if (glyphs < 2) return filter(gold, timing); // handled before the base is connected
        const QString name = "order" + n(inputs) + ".png";
        if (!order.save(folder.filePath(name))) {
            error = "无法保存字幕高亮图层。";
            return base;
        }
        const QString map = input(name, {"-framerate", ffmpegRate(o.fps)}) + "V:0]";
        const int h = qMax(1, qRound(order.height() * fm.lineSpacing()));
        const QString fit = h < o.height ? "pad=" + n(o.width) + ":" + n(o.height) + ":0:(oh-ih)/2"
                                          : "crop=" + n(o.width) + ":" + n(o.height) + ":0:(ih-oh)/2";
        const auto mask = filter(map, timing + ",format=gray16le,geq=lum='65535*lte(lum(X,Y),(T+" +
            seconds(local) + ")*" + n(timed?65535:glyphs) + "/" + seconds(clip.duration()) +
            (timed?"+0.5":"+0.000001") + ")':interpolation=nearest,scale=" + n(o.width) + ":" + n(h) +
            ":flags=neighbor," + fit + ",format=gbrap");
        if (reveal) {
            const QString alpha=label(), color=label();
            lines << filter(base,timing+",format=gbrap")+"split"+alpha+color;
            const auto visible=filter(filter(alpha,"alphaextract")+filter(mask,"extractplanes=g"),"blend=all_mode=multiply");
            return filter(color+visible,"alphamerge");
        }
        const auto plain = filter(base, timing + ",format=gbrap");
        const auto bright = filter(gold, timing + ",format=gbrap");
        return filter(plain + bright + mask, "maskedmerge=planes=7");
    }
    QString mix(const QStringList &names) {
        if (names.length() == 1) return names.front();
        return filter(names.join(""), "amix=inputs=" + n(names.size()) +
                      ":duration=longest:normalize=0:dropout_transition=0");
    }
    void finishAudio(qint64 samples) {
        QString silence = filter("", "anullsrc=r=48000:cl=stereo,atrim=end_sample=" + n(samples));
        if (!voices.isEmpty() && !ducked.isEmpty()) {
            const QString voice = mix(voices);
            const QString side = label(), direct = label();
            lines << voice + "asplit" + side + direct;
            // Pad both streams so the compressor releases after the last word
            // and leaves the rest of the music audible.
            const QString control = filter(side, "apad=whole_len=" + n(samples));
            normal << direct << filter(mix(ducked) + control,
                        "sidechaincompress=threshold=0.025:ratio=8:attack=12:release=320");
        } else {
            normal << voices << ducked;
        }
        normal.prepend(silence);
        lines << mix(normal) + "alimiter=limit=0.98:level=0:latency=1,apad,atrim=end_sample=" +
                 n(samples) + ",asetpts=N/SR/TB[a]";
    }
    // Evaluate tracking positions once per frame, not once per pixel. Draw
    // a small moving mask and scale it to the actual fitted layer dimensions.
    QString tracked(const QString &source,const Clip &c,qint64 local,qint64 count,bool mosaic) {
        const auto x=centreExpression(c,local,1).replace('T','t');
        const auto y=centreExpression(c,local,2).replace('T','t');
        const int w=qMax(2,qRound(768*param(c.fx,"regionW",.005,1,.35)));
        const int h=qMax(2,qRound(432*param(c.fx,"regionH",.005,1,.35)));
        QImage stamp(w,h,QImage::Format_Grayscale8);
        stamp.fill(Qt::white);
        if(!mosaic && c.mask=="circle") {
            stamp.fill(Qt::black);
            QPainter p(&stamp);
            p.setRenderHint(QPainter::Antialiasing);
            p.setBrush(Qt::white);p.setPen(Qt::NoPen);p.drawEllipse(stamp.rect());
        }
        const auto file="stamp"+n(inputs)+".png";
        if(!stamp.save(folder.filePath(file))) { error="无法创建跟踪蒙版。";return source; }
        const auto stampStream=input(file,{"-framerate",ffmpegRate(o.fps)})+"V:0]";
        const auto bg=filter("","color=black:s=768x432:r="+ffmpegRate(o.fps)+",trim=end_frame="+n(count));
        const auto mask=filter(bg+stampStream,"overlay=x='W*"+x+"-w/2':y='H*"+y+"-h/2':format=rgb:eval=frame");
        const auto ref=label(),a=label(),b=label();
        lines<<filter(source,"format=gbrap")+"split=3"+ref+a+b;
        const auto feather=c.feather>0?",gblur=sigma="+n(c.feather*qMin(w,h)*.18):QString{};
        const auto negate=c.fx.value("maskInvert").toBool()?",negate":QString{};
        const auto gray=filter(filter(mask,"format=gray"+feather+negate)+ref,"scale=w=rw:h=rh,format=gray");
        if(mosaic) {
            const auto pix=filter(b,"pixelize=w="+n(c.mosaic)+":h="+n(c.mosaic));
            return filter(a+pix+filter(gray,"format=gbrap"),"maskedmerge=planes=7");
        }
        const auto alpha=filter(filter(b,"alphaextract")+gray,"blend=all_mode=multiply");
        return filter(a+alpha,"alphamerge");
    }
    QString color(const QString &source, const Clip &c, qint64 local,qint64 count=0) {
        QStringList fx;
        if (c.brightness || c.contrast != 1 || c.saturation != 1)
            fx << "eq=brightness=" + n(c.brightness) + ":contrast=" + n(c.contrast) +
                  ":saturation=" + n(c.saturation);
        if (c.temperature)
            fx << "colorbalance=rm=" + n(c.temperature) + ":bm=" + n(-c.temperature);
        if (c.hue) fx << "hue=h=" + n(c.hue);
        if (c.exposure) fx << "exposure=exposure=" + n(c.exposure);
        const int temporal=c.fx.value("motionBlur").toInt();
        if (temporal>=2 && temporal<=16) fx << "tmix=frames="+n(temporal);
        if (c.blur > 0) fx << "gblur=sigma=" + n(c.blur);
        if (c.sharpen > 0) fx << "unsharp=5:5:" + n(c.sharpen);
        if (c.vignette > 0) fx << "vignette=angle=" + n(qMin(1., c.vignette) * 1.5707963267948966);
        QString out = fx.isEmpty() ? source : filter(source, fx.join(','));
        if (c.mosaic>0) {
            const auto effect="pixelize=w="+n(c.mosaic)+":h="+n(c.mosaic);
            if(!c.fx.value("region").toBool()) out=filter(out,effect);
            else if(count && c.fx.contains("tracking")) out=tracked(out,c,local,count,true);
            else {
                const auto before=label(), after=label();
                lines<<out+"split"+before+after;
                // 4:4:4 avoids mismatched mask coordinates in chroma planes.
                const auto raw=filter(before,"format=yuva444p");
                const auto pix=filter(after,"format=yuva444p,"+effect);
                const auto mask=maskExpression(c,local,true);
                out=filter(raw+pix,"blend=all_expr='A+(B-A)*("+mask+")'");
            }
        }
        if (!c.lut.isEmpty() && c.lutStrength > 0) {
            // Never embed user-controlled paths into a filter expression.
            const QString file = "look" + n(labels) + ".cube";
            const QString path = folder.filePath(file);
            if (QFile::exists(path)) QFile::remove(path);
            if (!QFile::copy(c.lut, path)) error = "无法读取 LUT 文件。\n" + c.lut;
            const auto before = label(), after = label();
            lines << out + "split" + before + after;
            const QString lut = filter(after, "lut3d=file=" + file);
            out = filter(before + lut, "blend=all_expr='A*(1-" + n(c.lutStrength) + ")+B*" + n(c.lutStrength) + "'");
        }
        if (c.fx.contains("grade")) {
            grading::Grade grade;
            const auto data=QJsonObject::fromVariantMap(c.fx.value("grade").toMap());
            const auto invalid=grade.read(data);
            if (!invalid.isEmpty()) error=invalid;
            else if (!data.isEmpty() && grade.strength>0) {
                const QString file="grade"+n(labels)+".cube";
                if (!grade.writeLut(folder.filePath(file))) error="无法写入临时调色 LUT";
                else out=filter(out,"lut3d=file="+file+":interp=tetrahedral");
            }
        }
        return out;
    }

    // Each layer has clip-local time for its filters, then output-window
    // time for the final overlay. This keeps animations aligned after seeks.
    void overlay(const QString &source, qint64 start, qint64 stop,
                 const QString &x = "0", const QString &y = "0",const QString &blend={})
    {
        const auto timed = filter(source, "settb=1/(" + ffmpegRate(o.fps) + "),setpts=PTS+" + n(start));
        const QString visible = "between(t," + n((start - .25) / o.fps) + "," + n((stop - .25) / o.fps) + ")";
        const QString params="overlay=x='(W-w)/2+W*(" + x + ")':y='(H-h)/2+H*(" + y +
            ")':eval=frame:eof_action=repeat:enable='" + visible + "'";
        static const QStringList modes={"multiply","screen","overlay","softlight","addition","difference"};
        if(!modes.contains(blend)) {
            canvas=filter(canvas+timed,params+(o.alpha?":format=rgb":""));
            return;
        }
        const auto original=label(),base=label(),matte=label();
        lines << filter(canvas,"format=gbrap")+"split=3"+original+base+matte;
        const auto src=label(),alpha=label();
        const auto transparent=filter(matte,"format=rgba,colorchannelmixer=aa=0");
        lines<<filter(transparent+timed,params+":format=rgb,format=gbrap")+"split"+src+alpha;
        const auto mask=filter(alpha,"alphaextract,format=gbrap");
        const auto combined=filter(base+src,"blend=all_mode="+blend);
        canvas=filter(original+combined+mask,"maskedmerge=planes=7");
    }

    void adjustment(const Clip &c,qint64 start,qint64 end) {
        const auto original=label(),copy=label();
        lines << canvas+"split"+original+copy;
        const auto changed=color(copy,c,0);
        const auto visible="between(T,"+n((start-.25)/o.fps)+","+n((end-.25)/o.fps)+")";
        canvas=filter(original+changed,"blend=all_expr='A+(B-A)*"+n(c.opacity)+"*"+visible+"'");
    }

    QString freeMask(const QString &src,const Clip &c) {
        const auto points=c.fx.value("polygon").toList();
        if(points.size()<3||points.size()>128) return src;
        QPolygonF shape;
        for(const auto &point:points) {
            const auto xy=point.toList();
            if(xy.size()!=2) return src;
            shape<<QPointF(qBound(0.,xy[0].toDouble(),1.)*o.width,qBound(0.,xy[1].toDouble(),1.)*o.height);
        }
        QImage map(o.width,o.height,QImage::Format_Grayscale8);
        const bool invert=c.fx.value("maskInvert").toBool();
        map.fill(invert?Qt::white:Qt::black);
        QPainter pen(&map);
        pen.setRenderHint(QPainter::Antialiasing);
        pen.setPen(Qt::NoPen);
        pen.setBrush(invert?Qt::black:Qt::white);
        pen.drawPolygon(shape);
        pen.end();
        const auto path="shape"+n(inputs)+".png";
        if(!map.save(folder.filePath(path))) { error="无法写入蒙版。"; return src; }
        const auto mask=input(path,{"-framerate",ffmpegRate(o.fps)})+"V:0]";
        const auto copy=label(),alpha=label();
        lines << filter(src,"format=rgba")+"split"+copy+alpha;
        const auto size=label(),original=label();
        lines << copy+"split"+size+original;
        const auto feather=c.feather>0?",gblur=sigma="+n(c.feather*qMin(o.width,o.height)*.1):QString{};
        const auto rescaled=filter(mask+size,"scale=w=rw:h=rh,format=gray"+feather);
        const auto out=filter(filter(alpha,"alphaextract")+rescaled,"blend=all_mode=multiply");
        return filter(original+out,"alphamerge");
    }

    void layer(QString src, const Clip &c, qint64 first, qint64 count, qint64 hold,
               qint64 local, bool heldOnly)
    {
        const QString t = "(t+" + seconds(local) + ")";
        const QString T = "(T+" + seconds(local) + ")";
        const QString clock = "(t+" + n(local / 1000. - double(first) / o.fps) + ")";
        QString chain;
        if (c.isImage() || c.isText()) chain = "trim=end_frame=1,";
        else if (heldOnly) chain = c.reverse ? "trim=end_frame=1," : "reverse,trim=end_frame=1,";
        else if (c.freeze || (o.encoder == "png"&&!o.sequence)) chain = "reverse,trim=end_frame=1,";
        else if (c.reverse) chain = "reverse,";
        chain += "settb=AVTB,setpts=(PTS-STARTPTS)/" + n(c.speed) +
                 ",tpad=stop_mode=clone:stop_duration=" + n(1. + double(count) / o.fps);
        if(c.fx.value("optical").toBool() && !c.isImage() && !c.isText() && !c.freeze && count>3)
            chain+=",minterpolate=fps="+ffmpegRate(o.fps)+":mi_mode=mci:mc_mode=aobmc:me_mode=bidir";
        chain+=",fps=" + ffmpegRate(o.fps) + ":start_time=0,trim=end_frame=" + n(count);
        if (hold) chain += ",tpad=stop_mode=clone:stop=" + n(hold);
        if (c.isText() && (c.highlight||c.animation=="typewriter")) {
            src = highlight(src, c, chain, local);
            chain = "null";
        }
        if (c.cropLeft || c.cropRight || c.cropTop || c.cropBottom)
            chain += ",crop=w='max(2,iw*" + n(1 - c.cropLeft - c.cropRight) +
                     ")':h='max(2,ih*" + n(1 - c.cropTop - c.cropBottom) +
                     ")':x=iw*" + n(c.cropLeft) + ":y=ih*" + n(c.cropTop);
        if (c.flipH) chain += ",hflip";
        if (c.flipV) chain += ",vflip";
        if (c.fx.value("stabilize").toBool() && !c.isImage() && !c.isText() && !c.freeze)
            chain+=",deshake=rx=16:ry=16:edge=mirror:blocksize=8";
        src = filter(src, chain);

        const qint64 duration = qMin<qint64>(c.transitionMs, c.duration());
        const QString trans = duration > local ? c.transition : QString{};
        const QString anim = c.isText() ? c.animation : QString{};
        const qint64 intro = qMin<qint64>(350, c.duration() / 2);
        if (!c.track && project.blurBackground) {
            const auto bg = label(), main = label();
            lines << src + "split" + bg + main;
            src = main;
            const QString backdrop = filter(bg, QString(
                "scale=%1:%2:force_original_aspect_ratio=increase,crop=%1:%2,setsar=1,gblur=sigma=18")
                .arg(o.width).arg(o.height));
            overlay(backdrop, first, first + count + hold);
        }
        QString scale = "(" + curve(c, &Keyframe::scale, t) + ")";
        if (trans == "zoomin") scale += "*(0.65+0.35*" + ramp(t, duration) + ")";
        if (anim == "zoom")
            scale += "*(0.75+0.25*" + ramp(t, intro) + "*" + ramp(seconds(c.duration()) + "-" + t, intro) + ")";
        if (anim=="bounce") scale+="*(1-0.34*exp(-6*"+ramp(t,intro)+")*cos(10*"+ramp(t,intro)+"))";
        const QString rotate = curve(c, &Keyframe::rotation, t);
        // Fit the cropped display aspect to the output. Preserve alpha in PNG,
        // GIF and text inputs before adding a user-defined key or shape mask.
        const QString fit = QString("scale=w='max(2,trunc(min(%1,%2*dar)/2)*2)'"
                                    ":h='max(2,trunc(min(%2,%1/dar)/2)*2)',setsar=1")
                                 .arg(o.width).arg(o.height);
        src = filter(src, fit);
        src = color(src, c,local,count+hold);
        if (!c.chroma.isEmpty())
            src = filter(src, "chromakey=" + rgb(c.chroma) + ":" + n(qBound(.01, c.similarity, 1.)) + ":0.05");
        QString alpha = curve(c, &Keyframe::opacity, T);
        QString alphaFactor;
        if(c.mask=="polygon") src=freeMask(src,c);
        else if ((c.mask=="circle"||c.mask=="rect")&&c.fx.value("region").toBool()&&c.fx.contains("tracking"))
            src=tracked(src,c,local,count+hold,false);
        else if (!c.mask.isEmpty()) alphaFactor += "*(" + maskExpression(c,local) + ")";
        if (trans == "fade" || trans == "dissolve" || trans == "cross" || trans == "zoomin")
            alphaFactor += "*" + ramp(T, duration);
        if (anim == "fade")
            alphaFactor += "*" + ramp(T, intro) + "*" + ramp(seconds(c.duration()) + "-" + T, intro);
        if (trans == "fadeblack" || trans == "fadewhite") {
            const QString colorName = trans == "fadeblack" ? "black" : "white";
            src = filter(src, "setpts=PTS+" + seconds(local) + "/TB,fade=t=in:d=" +
                         seconds(duration) + ":color=" + colorName + ",setpts=PTS-STARTPTS");
        }
        if (!alphaFactor.isEmpty() || alpha.contains('T')) {
            src = filter(src, "format=yuva444p,geq=lum='lum(X,Y)':cb='cb(X,Y)':cr='cr(X,Y)'"
                         ":a='alpha(X,Y)*(" + alpha + ")" + alphaFactor + "':interpolation=nearest");
        } else if (alpha != "1") {
            src = filter(src, "format=rgba,colorchannelmixer=aa=" + alpha);
        }
        if (rotate != "0") {
            const QString diagonal = "ceil(hypot(iw,ih)/2)*2";
            src = filter(src, "format=rgba,rotate=angle='(" + rotate + ")*PI/180':ow='" + diagonal +
                         "':oh='" + diagonal + "':c=none");
        }
        if (scale != "(1)")
            src = filter(src, "scale=w='max(2,trunc(iw*" + scale + "/2)*2)'"
                         ":h='max(2,trunc(ih*" + scale + "/2)*2)':eval=frame,setsar=1");
        QString x = curve(c, &Keyframe::x, clock);
        QString y = curve(c, &Keyframe::y, clock);
        if (trans == "slideleft") x += "+1-" + ramp(clock, duration);
        if (anim == "slide")
            y += "+1-" + ramp(clock, intro) + "*" + ramp(seconds(c.duration()) + "-" + clock, intro);
        if(anim=="scroll") y+="+1-2*"+ramp(clock,c.duration());
        overlay(src, first, first + count + hold, x, y,c.fx.value("blend").toString());
        if (!c.caption.trimmed().isEmpty() && !c.isText())
            overlay(image(c), first, first + count);
    }
};
} // namespace

QVector<qint64> renderCuts(const Project &project, const ExportOptions &settings)
{
    const auto frame = [&](qint64 ms) { return qRound64((ms - settings.startMs) * settings.fps / 1000.); };
    const auto total = qMax<qint64>(1, frame(settings.endMs));
    QVector<qint64> cuts{0};
    auto timeline = spans(project);
    std::sort(timeline.begin(), timeline.end(), [](const Span &a, const Span &b) { return a.start < b.start; });
    int inputs = 0, length = 0;
    for (const auto &span : std::as_const(timeline)) {
        const Clip &c = *span.clip;
        const qint64 start = qMax<qint64>(0, frame(span.start));
        const qint64 end = qMin(total, frame(span.end + span.hold));
        if (end <= start) continue;
        if (start > cuts.last() && (inputs >= 12 || length > 18000)) {
            cuts << start;
            inputs = length = 0;
        }
        ++inputs;
        length += int(c.media.path.length()) + 128;
        if (c.reverse && !c.freeze && !c.isImage()) {
            // reverse/areverse buffer their input. Split long reverse shots
            // into bounded working sets instead of decoding an entire movie.
            const double pixels = double(c.media.width) * c.media.height;
            const double seconds = qBound(.5, 256e6 / qMax(1., pixels * 3 * 60.), 12.);
            const auto step = qMax<qint64>(1, qRound64(settings.fps * seconds / c.speed));
            for (qint64 cut = start + step; cut < end; cut += step) cuts << cut;
        }
    }
    cuts << total;
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    return cuts;
}

bool buildRenderGraph(const Project &project, const ExportOptions &o, qint64 firstFrame, qint64 nextFrame,
                      const QString &folder, bool video, bool audio, bool staging,
                      QStringList &args, QString &error)
{
    Graph g{project, o, QDir(folder), args, error, {}, {}, {}, {}, 0, 0, {}};
    const auto size = nextFrame - firstFrame;
    const auto ms = [&](qint64 frame) { return o.startMs + qRound64(frame * 1000. / o.fps); };
    const auto frame = [&](qint64 value) {
        if ((o.encoder == "png"&&!o.sequence) || (o.endMs - o.startMs) * o.fps < 500)
            return value > o.startMs ? 1LL : 0LL;
        return qRound64((value - o.startMs) * o.fps / 1000.);
    };
    const auto sample = [&](qint64 index) { return qRound64(index * 48000. / o.fps); };
    const auto baseSample = sample(firstFrame);
    const bool lastWindow = nextFrame >= qMax<qint64>(1, frame(o.endMs));
    const auto windowStop = lastWindow ? o.endMs : ms(nextFrame);
    // Keep audio edits on the 48 kHz grid, even when the requested start
    // falls between video frames. Only the final movie length is frame-snapped.
    const auto stopSample = !video && lastWindow ? (o.endMs - o.startMs) * 48 : sample(nextFrame);
    const auto samples = stopSample - baseSample;
    if (video)
        g.canvas = g.filter("", QString("color=c=%1:s=%2x%3:r=%4,trim=end_frame=%5")
                            .arg(o.alpha?"black@0":rgb(project.background)).arg(o.width).arg(o.height).arg(ffmpegRate(o.fps)).arg(size)
                            +(o.alpha?",format=rgba":""));
    const auto timeline = spans(project);
    const bool solo=std::any_of(project.tracks.cbegin(),project.tracks.cend(),[](const Track &t){return t.fx.value("solo").toBool();});
    for (const auto &span : timeline) {
        const Clip &c = *span.clip;
        const auto &track = project.tracks.at(c.track);
        const auto begin = qMax(firstFrame, frame(span.start));
        const auto end = qMin(nextFrame, frame(span.end));
        const auto until = qMin(nextFrame, frame(span.end + span.hold));
        const bool draw = video && !track.hidden && !c.isAudio() && until > begin &&
                          c.media.kind != MediaKind::Audio && (!c.isText() || !c.caption.trimmed().isEmpty());
        const auto audioStart = qMax(baseSample, (span.start - o.startMs) * 48);
        const auto audioStop = qMin(stopSample, (span.end - o.startMs) * 48);
        const bool sound = audio && audioStop > audioStart && !track.muted && !c.freeze && c.media.hasAudio
            && (!solo||track.fx.value("solo").toBool());
        if (!draw && !sound) continue;
        if(c.isText() && c.fx.value("adjustment").toBool()) {
            if(draw) g.adjustment(c,begin-firstFrame,end-firstFrame);
            continue;
        }
        const bool heldOnly = draw && end <= begin && !c.freeze;
        const auto local = heldOnly ? c.duration() - 1 : qMax<qint64>(0, ms(firstFrame) - span.start);
        QString src;
        if (c.isText()) {
            src = g.image(c);
        } else {
            QStringList options;
            if (draw && c.media.kind==MediaKind::Video && o.hardwareDecode) options<<"-hwaccel"<<"auto";
            if (c.isImage()) {
                options << "-framerate" << ffmpegRate(o.fps);
            } else {
                const auto at = qRound64(local * c.speed);
                const auto last = qMin(span.end, windowStop) - span.start;
                const auto sourceEnd=c.outMs-c.inMs+(span.crossOut?qMin(qRound64(span.crossOut*c.speed),
                        c.reverse?c.inMs:c.media.durationMs-c.outMs):0);
                const auto to = qMin(sourceEnd, qRound64(last * c.speed));
                qint64 from = c.reverse ? c.outMs - to : c.inMs + at;
                qint64 len = qMax<qint64>(1, to - at);
                if (heldOnly) {
                    len = qMin<qint64>(250, c.outMs - c.inMs);
                    from = c.reverse ? c.inMs : c.outMs - len;
                }
                // Locate the last decoded frame at or before the chosen time.
                // A direct seek can skip the final frame when there is no
                // later presentation timestamp in the input.
                if (!heldOnly && (c.freeze || (o.encoder == "png"&&!o.sequence))) {
                    const auto target = c.freeze ? c.inMs :
                        qBound(c.reverse?c.outMs-sourceEnd:c.inMs, c.reverse ? c.outMs - at - 1 : c.inMs + at,
                               c.reverse?c.outMs-1:c.inMs+sourceEnd-1);
                    from = qMax<qint64>(0, target - 200);
                    len = target - from + 1;
                }
                options << "-ss" << seconds(from) << "-t" << seconds(len);
            }
            src = g.input(QFileInfo(c.media.path).absoluteFilePath(), options);
        }
        if (sound) {
            const auto stream=qBound(0,c.fx.value("audioStream").toInt(),qMax(0,c.media.audioStreams-1));
            const auto audioLabel = g.filter(src + "a:"+n(stream)+"]", audioChain(c,track,span,local,audioStart - baseSample,
                                                                      audioStop - audioStart));
            if (c.track == 6) g.voices << audioLabel;
            else if (c.duck) g.ducked << audioLabel;
            else g.normal << audioLabel;
        }
        if (draw) {
            const auto frames = qMax<qint64>(1, end - begin);
            g.layer(c.isText() ? src : src + "V:0]", c, begin - firstFrame, frames,
                    until - begin - frames, local, heldOnly);
        }
        if (!error.isEmpty()) return false;
    }
    if (video) {
        if (o.encoder == "gif" && !staging) {
            g.lines << g.canvas + "split[g1][g2]" << "[g1]palettegen=stats_mode=single[palette]"
                    << "[g2][palette]paletteuse=new=1:dither=bayer[v]";
        } else g.lines << g.canvas + (o.alpha?"format=rgba[v]":"format=yuv420p[v]");
    }
    if (audio) g.finishAudio(samples);
    const auto data = g.lines.join(";\n").toUtf8();
    QFile file(g.folder.filePath("render.ffgraph"));
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.flush()) {
        error = "无法写入渲染参数，请检查可用磁盘空间。";
        return false;
    }
    args << "-/filter_complex" << "render.ffgraph";
    if (video) args << "-map" << "[v]";
    if (audio) args << "-map" << "[a]";
    return true;
}
