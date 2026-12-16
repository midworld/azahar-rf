// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <atomic>
#include <QByteArray>
#include <QString>

class QNetworkAccessManager;
class QWidget;

namespace QtShaderPack {

constexpr qsizetype MaxDownload = 128 * 1024 * 1024;

// The caller owns a private staging directory and only publishes a complete pack.
bool Extract(const QByteArray& zip, const QString& staging, const std::atomic_bool& cancelled);
bool Download(QWidget* parent, QNetworkAccessManager& network);

} // namespace QtShaderPack
