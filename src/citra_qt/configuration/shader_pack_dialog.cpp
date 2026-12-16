// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <fcntl.h>
#include <memory>
#include <stdio.h>
#include <unistd.h>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProgressBar>
#include <QPushButton>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include "citra_qt/configuration/shader_pack.h"
#include "video_core/post_processing.h"

namespace QtShaderPack {
namespace {

QString PresetFolder() {
    return QDir::cleanPath(QString::fromStdString(VideoCore::GetShaderPresetFolder()));
}

// Only create the two application subdirectories. Never follow a replacement link.
bool PrepareRoot(const QString& root) {
    const QString shaders = QFileInfo(root).absolutePath();
    for (const QString& name : {shaders, root}) {
        if (QFileInfo(name).isSymLink() || !QDir().mkpath(name) || QFileInfo(name).isSymLink()) {
            return false;
        }
    }
    const QFileInfo target(root + QStringLiteral("/Libretro"));
    return !target.exists() && !target.isSymLink();
}

struct Transfer {
    explicit Transfer(const QString& root)
        : staging(QFileInfo(root).absolutePath() + QStringLiteral("/.slang-XXXXXX")) {}
    QTemporaryDir staging;
    QByteArray bytes;
    std::atomic_bool cancelled{false};
};

class PackDialog final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(ShaderPack)

public:
    PackDialog(QWidget* parent, QNetworkAccessManager& network)
        : QDialog(parent), status(new QLabel(this)), progress(new QProgressBar(this)),
          buttons(new QDialogButtonBox(QDialogButtonBox::Cancel, this)) {
        setWindowTitle(tr("Download shader pack"));
        setMinimumWidth(430);
        auto* layout = new QVBoxLayout(this);
        auto* title = new QLabel(tr("Libretro Slang shaders"), this);
        title->setStyleSheet(QStringLiteral("font-weight: bold"));
        layout->addWidget(title);
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        status->setText(tr("Download from buildbot.libretro.com and install in shaders/slang/Libretro. "
                           "Existing files will not be replaced. Select a preset after installation. "
                           "Only install shaders you trust."));
        layout->addWidget(status);
        progress->hide();
        layout->addWidget(progress);
        auto* install = buttons->addButton(tr("Download and install"), QDialogButtonBox::ActionRole);
        install->setObjectName(QStringLiteral("download_shader_pack"));
        connect(install, &QPushButton::clicked, this, [this, &network, install] {
            install->setEnabled(false);
            Start(network);
        });
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);
    }

    ~PackDialog() override {
        if (transfer) {
            transfer->cancelled.store(true);
        }
        if (reply) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }

private:
    void Fail(const QString& error) {
        status->setText(error);
        progress->hide();
        buttons->setStandardButtons(QDialogButtonBox::Close);
    }

    void Start(QNetworkAccessManager& network) {
        if (!PrepareRoot(root)) {
            Fail(tr("The Libretro folder already exists or the shader folder is unavailable."));
            return;
        }
        transfer = std::make_shared<Transfer>(root);
        if (!transfer->staging.isValid()) {
            Fail(tr("Could not create a temporary shader folder."));
            return;
        }
        QNetworkRequest request(
            QUrl(QStringLiteral("https://buildbot.libretro.com/assets/frontend/shaders_slang.zip")));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::SameOriginRedirectPolicy);
        request.setMaximumRedirectsAllowed(3);
        request.setTransferTimeout(30000);
        request.setRawHeader("Accept-Encoding", "identity");
        status->setText(tr("Downloading the Libretro shader pack…"));
        progress->setRange(0, 0);
        progress->show();
        reply = network.get(request);
        reply->setReadBufferSize(256 * 1024);
        connect(reply, &QNetworkReply::readyRead, this, [this] {
            if (!Receive()) {
                reply->abort();
            }
        });
        connect(reply, &QNetworkReply::finished, this, [this] {
            const bool received = Receive();
            const auto expected = reply->header(QNetworkRequest::ContentLengthHeader);
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const bool complete = !expected.isValid() ||
                                  expected.toLongLong() == transfer->bytes.size();
            const bool success = received && complete && code == 200 &&
                                 reply->error() == QNetworkReply::NoError;
            reply->deleteLater();
            reply = nullptr;
            if (!success) {
                Fail(tr("Download failed, was incomplete or exceeded 128 MiB."));
                return;
            }
            status->setText(tr("Checking and unpacking shaders…"));
            progress->setRange(0, 0);
            auto* watcher = new QFutureWatcher<bool>(this);
            connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher] {
                if (!watcher->result()) {
                    Fail(tr("The pack is invalid, too large or could not be written."));
                    return;
                }
                // Commit on the dialog thread only. Closing the dialog drops this callback.
                const auto source = QFile::encodeName(transfer->staging.path());
                const int folder = ::open(QFile::encodeName(root).constData(),
                                        O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
                const bool installed = folder >= 0 && PrepareRoot(root) &&
                                       renameat2(AT_FDCWD, source.constData(), folder, "Libretro",
                                                 RENAME_NOREPLACE) == 0;
                if (folder >= 0) {
                    ::close(folder);
                }
                if (!installed) {
                    Fail(tr("Could not install the pack without replacing existing files."));
                    return;
                }
                transfer->staging.setAutoRemove(false);
                accept();
            });
            watcher->setFuture(QtConcurrent::run([work = transfer] {
                return Extract(work->bytes, work->staging.path(), work->cancelled);
            }));
        });
    }

    bool Receive() {
        const qint64 length = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong();
        if (length > MaxDownload) {
            return false;
        }
        while (reply->bytesAvailable() > 0) {
            const auto data = reply->read(64 * 1024);
            if (data.isEmpty() || data.size() > MaxDownload - transfer->bytes.size()) {
                return false;
            }
            transfer->bytes.append(data);
        }
        if (length > 0) {
            progress->setRange(0, static_cast<int>(length));
            progress->setValue(static_cast<int>(transfer->bytes.size()));
        }
        return true;
    }

    const QString root = PresetFolder();
    QLabel* status;
    QProgressBar* progress;
    QDialogButtonBox* buttons;
    QNetworkReply* reply = nullptr;
    std::shared_ptr<Transfer> transfer;
};

} // Anonymous namespace

bool Download(QWidget* parent, QNetworkAccessManager& network) {
    PackDialog dialog(parent, network);
    return dialog.exec() == QDialog::Accepted;
}

} // namespace QtShaderPack
