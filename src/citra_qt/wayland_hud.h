// Licensed under GPLv3 or any later version
#pragma once

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QImage>
#include <QPainter>
#include <QXmlStreamReader>
#include "video_core/renderer_vulkan/wayland_hud.h"

namespace Frontend {

// The helper atomically replaces the rows file. Watch its private directory
// so subsequent replacements keep working. Qt owns this object and all painting.
class HudRows final : public QFileSystemWatcher {
public:
    explicit HudRows(QObject* parent)
        : QFileSystemWatcher(parent),
          path(qEnvironmentVariable("AZAHAR_HUD_SOCKET") + QStringLiteral(".rows")) {
        connect(this, &QFileSystemWatcher::directoryChanged, this, &HudRows::Refresh);
        addPath(QFileInfo(path).absolutePath());
    }

    void Update(double fps, double speed) {
        active = fps >= 0;
        WaylandHud::Publish(fps, speed);
        // Fallback when the watcher could not be installed. Clear immediately on pause.
        if (!active || directories().isEmpty())
            Refresh();
    }

private:
    QString path;
    QByteArray previous;
    bool active{};

    void Refresh() {
        QFile file(path);
        QByteArray rows;
        if (active && file.open(QIODevice::ReadOnly) && file.size() <= 4096)
            rows = file.read(4096);
        if (rows == previous)
            return;
        previous = rows;
        if (rows.isEmpty() || !rows.contains('\t')) {
            WaylandHud::SetBitmap({});
            return;
        }

        using Bitmap = WaylandHud::Bitmap;
        auto bitmap = std::make_shared<Bitmap>();
        QImage image(reinterpret_cast<uchar*>(bitmap->rgba.data()), Bitmap::Width, Bitmap::Height,
                     QImage::Format_RGBA8888_Premultiplied);
        image.fill(QColor(12, 18, 25, 194));
        QPainter painter(&image);
        QFont font(QStringLiteral("Liberation Mono"));
        font.setStyleHint(QFont::Monospace);
        font.setBold(true);
        font.setPixelSize(20);
        painter.setFont(font);
        const QColor text(245, 247, 250);
        int y = 0;
        for (const auto& row : rows.split('\t')) {
            if (y >= 48)
                break;
            QXmlStreamReader xml(QByteArray("<row>") + row + "</row>");
            int x = 6;
            painter.setPen(text);
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isStartElement() && xml.name() == QLatin1String("span")) {
                    const QColor color(xml.attributes().value(QLatin1String("foreground")).toString());
                    if (color.isValid())
                        painter.setPen(color);
                } else if (xml.isEndElement()) {
                    painter.setPen(text);
                } else if (xml.isCharacters()) {
                    const auto part = xml.text().toString();
                    painter.drawText(QRect(x, y, Bitmap::Width - x, 24),
                                     Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine, part);
                    x += painter.fontMetrics().horizontalAdvance(part);
                }
            }
            y += 24;
        }
        painter.end();
        WaylandHud::SetBitmap(std::move(bitmap));
    }
};

inline void UpdateHudBitmap(double fps, double speed) {
    if (!WaylandHud::Enabled())
        return;
    static auto* rows = new HudRows(QCoreApplication::instance());
    rows->Update(fps, speed);
}
} // namespace Frontend
