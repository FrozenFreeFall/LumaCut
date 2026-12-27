#pragma once
#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QSaveFile>
#include <QVector>
#include <array>
#include <cmath>

// Shared by the editor, command validator, and headless render graph.
// A grade is stored as data, never an FFmpeg expression or a filename.
namespace grading {
using RGB = std::array<double,3>;
using Curve = QVector<QPointF>;
struct Band { double center=0,width=45,hue=0,saturation=0,lightness=0; };
struct Grade {
    std::array<Curve,4> curves;
    std::array<RGB,3> wheels{};
    QVector<Band> bands;
    double strength=1;

    QString read(const QJsonObject &o) {
        *this=Grade{};
        const QStringList channels{"master","red","green","blue"};
        const QStringList regions{"shadows","midtones","highlights"};
        for (auto it=o.begin();it!=o.end();++it) {
            const auto name=it.key();
            const auto v=it.value();
            if (name=="strength") {
                strength=v.toDouble(-1);
                if (strength<0 || strength>1) return "调色强度范围为 0 到 1";
            } else if (channels.contains(name)) {
                auto &curve=curves[channels.indexOf(name)];
                const auto points=v.toArray();
                if (points.size()<2 || points.size()>32) return name+" 曲线需要 2 至 32 个 [x,y] 控制点";
                for (const auto &p:points) {
                    const auto pair=p.toArray();
                    if (pair.size()!=2) return name+" 控制点格式应为 [x,y]";
                    const double x=pair[0].toDouble(-1),y=pair[1].toDouble(-1);
                    if (x<0 || x>1 || y<0 || y>1 || (!curve.isEmpty() && x<=curve.last().x()))
                        return name+" 曲线坐标应在 0 到 1 之间且横坐标严格递增";
                    curve<<QPointF(x,y);
                }
                if (curve.first().x()!=0 || curve.last().x()!=1) return name+" 曲线横坐标须从 0 到 1";
            } else if (regions.contains(name)) {
                auto &w=wheels[regions.indexOf(name)];
                const auto rgb=v.toArray();
                if (rgb.size()!=3) return name+" 色轮需要 [R,G,B]";
                for (int i=0;i<3;++i) {
                    w[i]=rgb[i].toDouble(-2);
                    if (qAbs(w[i])>1) return name+" 色轮偏移须在 -1 到 1 之间";
                }
            } else if (name=="hsl") {
                if (!v.isArray() || v.toArray().size()>12) return "HSL 最多包含 12 个色域";
                for (const auto &entry:v.toArray()) {
                    const auto b=entry.toObject();
                    const QStringList fields{"center","width","hue","saturation","lightness"};
                    if (!b.contains("center")) return "HSL 色域需要 center 色相角";
                    for (auto i=b.begin();i!=b.end();++i)
                        if (!fields.contains(i.key()) || !i.value().isDouble()) return "HSL 参数必须为有效数字 "+i.key();
                    Band band{b["center"].toDouble(),b["width"].toDouble(45),b["hue"].toDouble(),
                              b["saturation"].toDouble(),b["lightness"].toDouble()};
                    if (band.center<0 || band.center>360 || band.width<5 || band.width>180 ||
                        qAbs(band.hue)>180 || qAbs(band.saturation)>1 || qAbs(band.lightness)>1)
                        return "HSL 的 center 为 0–360°，width 为 5–180°，hue 为 ±180°，saturation 与 lightness 为 ±1";
                    bands<<band;
                }
            } else return "未知调色参数 "+name;
        }
        return {};
    }

    QJsonObject write() const {
        QJsonObject o;
        if (strength!=1) o["strength"]=strength;
        const QStringList channels{"master","red","green","blue"};
        for (int i=0;i<4;++i) {
            const auto &curve=curves[i];
            if (curve.isEmpty() || curve==Curve{{0,0},{1,1}}) continue;
            QJsonArray points;
            for (const auto &p:curve) points.append(QJsonArray{p.x(),p.y()});
            o[channels[i]]=points;
        }
        const QStringList regions{"shadows","midtones","highlights"};
        for (int i=0;i<3;++i) {
            const auto &w=wheels[i];
            if (w!=RGB{}) o[regions[i]]=QJsonArray{w[0],w[1],w[2]};
        }
        QJsonArray list;
        for (const auto &b:bands)
            list.append(QJsonObject{{"center",b.center},{"width",b.width},{"hue",b.hue},
                                    {"saturation",b.saturation},{"lightness",b.lightness}});
        if (!list.isEmpty()) o["hsl"]=list;
        return o;
    }

    static double interpolate(const Curve &curve,double x) {
        for (int i=1;i<curve.size();++i) {
            const auto &a=curve[i-1],&b=curve[i];
            if (x<=b.x()) return a.y()+(b.y()-a.y())*((x-a.x())/(b.x()-a.x()));
        }
        return x;
    }

    RGB apply(const RGB &rgb) const {
        RGB out{};
        for (int i=0;i<3;++i) out[i]=interpolate(curves[i+1],interpolate(curves[0],rgb[i]));
        const double y=.2126*out[0]+.7152*out[1]+.0722*out[2];
        // Smooth tone masks sum to one and avoid discontinuities at mid-gray.
        const double sh=(1-y)*(1-y),hi=y*y,mid=2*y*(1-y);
        for (int i=0;i<3;++i)
            out[i]=qBound(0.,out[i]+sh*wheels[0][i]+mid*wheels[1][i]+hi*wheels[2][i],1.);
        if (!bands.isEmpty()) {
            const auto color=QColor::fromRgbF(out[0],out[1],out[2]).toHsl();
            const double angle=color.hslHueF()*360.,sat=color.hslSaturationF(),light=color.lightnessF();
            double dh=0,ds=0,dl=0;
            if (sat>0) for (const auto &b:bands) {
                const double distance=std::abs(std::remainder(angle-b.center,360.));
                if (distance>=b.width) continue;
                const double t=1.-distance/b.width;
                const double w=t*t*(3.-2.*t)*qMin(1.,sat*8.);
                dh+=b.hue*w;ds+=b.saturation*w;dl+=b.lightness*w;
            }
            if (dh || ds || dl) {
                const double h=(angle+dh)/360.;
                const auto c=QColor::fromHslF(h-std::floor(h),qBound(0.,sat*(1.+ds),1.),qBound(0.,light+dl,1.)).toRgb();
                out={c.redF(),c.greenF(),c.blueF()};
            }
        }
        for (int i=0;i<3;++i) out[i]=rgb[i]+strength*(out[i]-rgb[i]);
        return out;
    }

    bool writeLut(const QString &path) const {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)) return false;
        QByteArray data="LUT_3D_SIZE 33\n";
        data.reserve(1100000);
        // .cube order runs red fastest, blue slowest.
        for (int b=0;b<33;++b) for (int g=0;g<33;++g) for (int r=0;r<33;++r) {
            const auto v=apply({r/32.,g/32.,b/32.});
            for (int i=0;i<3;++i) data+=QByteArray::number(v[i],'f',7)+(i==2?'\n':' ');
        }
        return file.write(data)==data.size() && file.commit();
    }
};
}
