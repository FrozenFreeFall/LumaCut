#include "Types.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <stdexcept>
#include <string>

namespace {
// Keep checks active in Release builds, including calls that mutate the model.
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error( \
    "Line " + std::to_string(__LINE__) + ": " #expr); } while (false)

Project sample(const QDir &root)
{
    Project p;
    p.width = 720;
    p.height = 1280;
    p.fps = 24;
    const Media a{root.filePath("素材/晨光 01.mp4"), 8000, 1920, 1080, true};
    const Media b{root.filePath("素材/海岸.mov"), 6000, 720, 1280, false};
    p.library = {a, b};
    p.clips = {{a, 250, 1250, 0.5, 0.75, "第一行\n第二行"},
               {b, 1000, 5000, 2.0, 0.0, "海岸"},
               {a, 4000, 5500, 1.0, 1.0, {}}};
    return p;
}

void editing()
{
    Project p;
    CHECK(p.duration() == 0 && p.indexAt(0) == -1);
    CHECK(!p.split(0) && !p.trim(0, 0, 100));
    p = sample(QDir::current());
    CHECK(p.duration() == 5500);
    CHECK(p.startOf(0) == 0 && p.startOf(1) == 2000 && p.startOf(2) == 4000);
    CHECK(p.indexAt(1999) == 0 && p.indexAt(2000) == 1);
    CHECK(p.indexAt(3999) == 1 && p.indexAt(4000) == 2);
    CHECK(p.indexAt(p.duration()) == 2);
    CHECK(timeCode(3723004) == "01:02:03.004");
    CHECK(!p.split(-1) && !p.split(p.duration()) && !p.split(2000));
    CHECK(!p.split(2049) && !p.split(3951));  // Only 98 source milliseconds left.
    CHECK(p.clips.size() == 3 && p.duration() == 5500);

    // 750 timeline ms at 2x equals 1500 source ms after the existing in-point.
    CHECK(p.split(2750));
    CHECK(p.clips.size() == 4 && p.duration() == 5500);
    CHECK(p.clips[1].inMs == 1000 && p.clips[1].outMs == 2500);
    CHECK(p.clips[2].inMs == 2500 && p.clips[2].outMs == 5000);
    CHECK(p.clips[2].speed == 2 && p.clips[2].volume == 0 && p.clips[2].caption == "海岸");
    CHECK(p.startOf(2) == 2750 && p.startOf(3) == 4000);
    CHECK(p.split(200));  // Exactly 100 source milliseconds at 0.5x.
    CHECK(p.clips[0].outMs == 350 && p.clips[1].inMs == 350);

    CHECK(!p.trim(-1, 0, 1000) && !p.trim(int(p.clips.size()), 0, 1000));
    CHECK(!p.trim(1, -1, 400) && !p.trim(1, 350, 8001));
    CHECK(!p.trim(1, 400, 499) && !p.trim(1, 500, 400));
    CHECK(!p.trim(1, 350, 1250));
    CHECK(p.clips[1].inMs == 350 && p.clips[1].outMs == 1250);
    CHECK(p.trim(1, 500, 600));
    CHECK(p.duration() == 3900 && p.startOf(2) == 400);
    CHECK(p.trim(1, 0, 8000));
    CHECK(p.startOf(2) == 16200);
    CHECK(p.library[0].durationMs == 8000 && p.clips[0].outMs == 350);

    Project longEdit;
    const Media source{"week.mp4", 604800000, 1920, 1080, false};
    longEdit.clips = {{source, 0, source.durationMs, 0.25, 1, {}},
                      {source, 0, source.durationMs, 0.25, 1, {}}};
    CHECK(longEdit.duration() == 4838400000LL);
    CHECK(longEdit.indexAt(2419200000LL) == 1);
    CHECK(longEdit.split(2419200400LL) && longEdit.clips[2].inMs == 100);
}

void persistence()
{
    QTemporaryDir temp;
    CHECK(temp.isValid());
    const QDir root(temp.path());
    CHECK(root.mkpath("素材") && root.mkpath("副本"));
    const QString path = root.filePath("工作样片.lcproj");
    const Project original = sample(root);
    QString error;
    CHECK(original.save(path, error));
    QFile file(path);
    CHECK(file.open(QIODevice::ReadOnly));
    const QByteArray bytes = file.readAll();
    file.close();
    const auto json = QJsonDocument::fromJson(bytes).object();
    const auto library = json["library"].toArray();
    CHECK(library.size() == 2 && library[0].toObject()["file"].toString() == "素材/晨光 01.mp4");
    Project live;
    CHECK(live.load(path, error) && error.isEmpty());
    CHECK(live.width == 720 && live.height == 1280 && live.fps == 24);
    CHECK(live.library.size() == 2 && live.clips.size() == 3);
    CHECK(live.library[0].hasAudio && !live.library[1].hasAudio);
    CHECK(live.mediaIndex(original.library[0].path.toUpper()) == 0);
    CHECK(live.clips[0].caption == original.clips[0].caption && live.clips[0].volume == 0.75);
    CHECK(live.duration() == original.duration() && live.clips[2].inMs == 4000);
    CHECK(live.clips[2].media.path == original.library[0].path);

    const QString copy = root.filePath("副本/新文件.lcproj");
    CHECK(QFile::copy(path, copy));
    Project moved;
    CHECK(moved.load(copy, error));
    CHECK(moved.clips[0].media.path == root.filePath("副本/素材/晨光 01.mp4"));
    Project invalid = original;
    invalid.library.removeLast();
    CHECK(!invalid.save(path, error) && !error.isEmpty());
    CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == bytes);
    file.close();

    // A failed load must leave the complete previous edit intact.
    const auto reject = [&](const QByteArray &bad) {
        QFile input(copy);
        CHECK(input.open(QIODevice::WriteOnly | QIODevice::Truncate));
        CHECK(input.write(bad) == bad.size());
        input.close();
        error.clear();
        CHECK(!live.load(copy, error) && !error.isEmpty());
        if (!live.save(path, error))
            throw std::runtime_error(("Re-saving the project failed: " + error).toStdString());
        CHECK(file.open(QIODevice::ReadOnly) && file.readAll() == bytes);
        file.close();
    };
    reject("{");
    reject("[]");
    for (const auto &key : {"format", "version", "library", "clips", "width", "height", "fps"}) {
        auto bad = json;
        bad.remove(key);
        reject(QJsonDocument(bad).toJson());
    }
    auto bad = json;
    bad["library"] = QJsonArray{library.at(0), library.at(0)};
    reject(QJsonDocument(bad).toJson());
    const QJsonObject badValues{{"source", 2}, {"in", -1}, {"out", 8001}, {"speed", 0},
                                {"volume", 1.5}, {"caption", QString(101, 'x')}};
    for (auto it = badValues.begin(); it != badValues.end(); ++it) {
        bad = json;
        auto edits = bad["clips"].toArray();
        auto tail = edits.last().toObject();
        tail[it.key()] = it.value();
        edits.replace(2, tail);
        bad["clips"] = edits;
        reject(QJsonDocument(bad).toJson());
    }
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    try {
        editing();
        persistence();
        qInfo() << "Timeline and project checks passed.";
        return 0;
    } catch (const std::exception &e) {
        qCritical() << e.what();
        return 1;
    }
}
