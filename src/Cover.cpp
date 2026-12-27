#include "Editor.h"
#include "Exporter.h"
#include "MediaReader.h"
#include "Preview.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressDialog>
#include <QPushButton>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <functional>

namespace {
// Draw in project coordinates in both the scaled preview and the final image.
// Moving the title never changes the project's clips or undo history.
class CoverCanvas final : public QWidget {
public:
    explicit CoverCanvas(const QImage &image) : source(image) {
        setMinimumSize(320, 240);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setCursor(Qt::CrossCursor);
    }
    QString title;
    QColor color = Qt::white;
    QFont font;
    QPointF anchor{.5, .5};
    bool backdrop = true;
    std::function<void(int, int)> positionChanged;

    QImage composed() const {
        if (title.isEmpty()) return source;
        auto result = source.convertToFormat(QImage::Format_RGB32);
        QPainter painter(&result);
        drawTitle(painter);
        painter.end();
        return result;
    }

private:
    const QImage source;
    QRectF bounds() const {
        const auto fitted = QSizeF(source.size()).scaled(size(), Qt::KeepAspectRatio);
        return {(width() - fitted.width()) / 2, (height() - fitted.height()) / 2,
                fitted.width(), fitted.height()};
    }
    void drawTitle(QPainter &p) const {
        if (title.isEmpty()) return;
        p.setRenderHint(QPainter::Antialiasing);
        p.setRenderHint(QPainter::TextAntialiasing);
        const int flags = Qt::AlignCenter | Qt::TextWrapAnywhere;
        const auto margin = qMax(2., qMin(source.width(), source.height()) * .04);
        const QRectF area = QRectF(source.rect()).adjusted(margin, margin, -margin, -margin);
        QFont fitted(font);
        QRectF text;
        for (;;) {
            p.setFont(fitted);
            text = p.boundingRect(area, flags, title);
            if (text.height() <= area.height() || fitted.pixelSize() <= 4) break;
            fitted.setPixelSize(qMax(4, int(fitted.pixelSize() * .9)));
        }
        text.moveCenter({source.width() * anchor.x(), source.height() * anchor.y()});
        text.moveLeft(qBound(area.left(), text.left(), qMax(area.left(), area.right() - text.width())));
        text.moveTop(qBound(area.top(), text.top(), qMax(area.top(), area.bottom() - text.height())));
        if (backdrop) {
            const auto pad = qMin(margin, fitted.pixelSize() * .35);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 0, 0, 165));
            p.drawRoundedRect(text.adjusted(-pad, -.45 * pad, pad, .45 * pad), pad * .5, pad * .5);
        }
        p.setPen(QColor(0, 0, 0, 165));
        p.drawText(text.translated(0, fitted.pixelSize() * .045), flags, title);
        p.setPen(color);
        p.drawText(text, flags, title);
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#101115"));
        const QRectF target = bounds();
        p.translate(target.topLeft());
        p.scale(target.width() / source.width(), target.height() / source.height());
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(0, 0, source);
        drawTitle(p);
    }
    void mousePressEvent(QMouseEvent *event) override { mouseMoveEvent(event); }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (!(event->buttons() & Qt::LeftButton) || !positionChanged) return;
        const auto area = bounds();
        const auto pt = event->position() - area.topLeft();
        positionChanged(qRound(pt.x() * 100 / area.width()), qRound(pt.y() * 100 / area.height()));
    }
};

QImage currentFrame(QWidget *parent, const Project &project, qint64 ms)
{
    QTemporaryDir temp;
    const auto ffmpeg = toolPath("ffmpeg");
    if (!temp.isValid() || ffmpeg.isEmpty()) {
        QMessageBox::warning(parent, "无法提取封面", "请检查 FFmpeg 和临时目录。");
        return {};
    }
    const auto path = temp.filePath("frame.png");
    Exporter exporter;
    ExportOptions options;
    options.startMs = ms;
    QProgressDialog progress("正在合成当前画面…", "取消", 0, 0, parent);
    progress.setWindowTitle("制作封面");
    progress.setMinimumDuration(0);
    QString error;
    QObject::connect(&progress, &QProgressDialog::canceled, &exporter, &Exporter::cancel);
    QObject::connect(&exporter, &Exporter::finished, &progress, [&](bool ok, const QString &info) {
        if (!ok) error = info;
        progress.accept();
    });
    exporter.start(project, path, ffmpeg, options);
    if (progress.exec() != QDialog::Accepted || progress.wasCanceled()) return {};
    QImage frame(path);
    if (frame.isNull())
        QMessageBox::warning(parent, "无法提取封面", error.isEmpty() ? "无法读取当前画面。" : error);
    return frame;
}

QString saveImage(QWidget *parent, const Project &project, const QString &projectPath,
                  const CoverCanvas &canvas)
{
    const auto base = projectPath.isEmpty() ? QString("LumaCut") : QFileInfo(projectPath).completeBaseName();
    const QDir pictures(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation));
    QString filter;
    auto path = QFileDialog::getSaveFileName(parent, "保存封面", pictures.filePath(base + "-封面"),
                                             "PNG 图片 (*.png);;JPEG 图片 (*.jpg *.jpeg)", &filter);
    if (path.isEmpty()) return {};
    auto suffix = QFileInfo(path).suffix().toLower();
    if (suffix != "png" && suffix != "jpg" && suffix != "jpeg") {
        suffix = filter.startsWith("JPEG") ? "jpg" : "png";
        path += "." + suffix;
        if (QFileInfo::exists(path) &&
            QMessageBox::question(parent, "覆盖确认", "是否替换已有图片？\n" + path) != QMessageBox::Yes)
            return {};
    }
    const QFileInfo dest(path);
    for (const auto &media : project.library) {
        if (dest == QFileInfo(media.path)) {
            QMessageBox::warning(parent, "保存失败", "封面不能覆盖素材库中的原图。");
            return {};
        }
    }
    QSaveFile file(path);
    const bool png = suffix == "png";
    if (!file.open(QIODevice::WriteOnly) ||
        !canvas.composed().save(&file, png ? "PNG" : "JPEG", png ? -1 : 95) || !file.commit()) {
        QMessageBox::warning(parent, "保存失败", "请检查图片格式、写入权限和可用磁盘空间。\n" + file.errorString());
        return {};
    }
    return path;
}
} // namespace

void Editor::saveCover()
{
    if (exporting || importing) return notice("请等待当前任务结束。");
    if (project.clips.isEmpty()) return notice("请先在时间线上添加素材。");
    QScopedValueRollback<bool> busy(exporting, true);
    preview->pause();
    const auto ms = qBound<qint64>(0, preview->position(), project.duration() - 1);
    const QImage frame = currentFrame(this, project, ms);
    if (frame.isNull()) return;

    QDialog dialog(this);
    dialog.setWindowTitle("制作封面");
    dialog.resize(880, 480);
    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(20, 18, 20, 18);
    root->setSpacing(14);
    auto *main = new QHBoxLayout;
    main->setSpacing(18);
    root->addLayout(main, 1);
    auto *view = new CoverCanvas(frame);
    main->addWidget(view, 1);
    auto *form = new QFormLayout;
    form->setSpacing(12);
    main->addLayout(form);
    auto *heading = new QLabel("封面标题");
    heading->setObjectName("heading");
    form->addRow(heading);
    auto *text = new QLineEdit;
    text->setMaxLength(100);
    text->setPlaceholderText("留空可直接保存当前画面");
    text->setMinimumWidth(230);
    form->addRow(text);
    auto *family = new QFontComboBox;
    family->setCurrentFont(QFont("Microsoft YaHei UI"));
    family->setMaximumWidth(200);
    form->addRow("字体", family);
    auto number = [&](const QString &name, int max, int value, const QString &suffix) {
        auto *spin = new QSpinBox;
        spin->setRange(0, max);
        spin->setValue(value);
        spin->setSuffix(suffix);
        form->addRow(name, spin);
        return spin;
    };
    const int edge = qMin(frame.width(), frame.height());
    auto *size = number("字号", qMax(8, edge / 2), qMax(8, edge / 10), " px");
    size->setMinimum(4);
    auto *color = new QPushButton;
    form->addRow("颜色", color);
    auto *x = number("水平", 100, 50, "%");
    auto *y = number("垂直", 100, 50, "%");
    auto *background = new QCheckBox("添加半透明底色");
    background->setChecked(true);
    form->addRow(background);
    auto *hint = new QLabel("在画面上拖动可调整标题位置。");
    hint->setObjectName("muted");
    form->addRow(hint);

    auto refresh = [&] {
        view->title = text->text().trimmed();
        view->font = family->currentFont();
        view->font.setBold(true);
        view->font.setPixelSize(size->value());
        view->anchor = {x->value() / 100., y->value() / 100.};
        view->backdrop = background->isChecked();
        view->update();
    };
    auto setColor = [&](QColor chosen) {
        if (!chosen.isValid()) return;
        view->color = chosen;
        color->setText(chosen.name().toUpper());
        color->setStyleSheet(QString("background:%1;color:%2").arg(chosen.name(),
                              chosen.lightness() > 130 ? "#101115" : "#ffffff"));
        view->update();
    };
    view->positionChanged = [x, y](int a, int b) { x->setValue(a); y->setValue(b); };
    connect(text, &QLineEdit::textChanged, &dialog, refresh);
    connect(family, &QFontComboBox::currentFontChanged, &dialog, refresh);
    connect(background, &QCheckBox::toggled, &dialog, refresh);
    for (auto *spin : {size, x, y}) connect(spin, &QSpinBox::valueChanged, &dialog, refresh);
    connect(color, &QPushButton::clicked, &dialog, [&] {
        setColor(QColorDialog::getColor(view->color, &dialog, "标题颜色"));
    });
    setColor(Qt::white);
    refresh();

    auto *bottom = new QHBoxLayout;
    root->addLayout(bottom);
    bottom->addWidget(new QLabel(QString("%1 × %2    ·    %3").arg(frame.width()).arg(frame.height()).arg(timeCode(ms))));
    bottom->addStretch();
    auto *buttons = new QDialogButtonBox;
    buttons->addButton("取消", QDialogButtonBox::RejectRole);
    buttons->addButton("保存封面", QDialogButtonBox::AcceptRole)->setObjectName("accent");
    bottom->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto path = saveImage(&dialog, project, projectPath, *view);
        if (path.isEmpty()) return;
        notice("封面已保存至 " + QDir::toNativeSeparators(path));
        dialog.accept();
    });
    text->setFocus();
    dialog.exec();
}
