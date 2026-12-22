#include <ModelPreviewService.h>

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include <miniz.h>

#include <cstring>
#include <iostream>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName("GeoPlatformTests");
    QCoreApplication::setApplicationName("ModelPreviewThumbnailCheck");
    QStandardPaths::setTestModeEnabled(true);
    const QDir fixtures(QStringLiteral(MODEL_PREVIEW_FIXTURES));
    QFile reference(fixtures.filePath("thumbnail.png"));
    if (!reference.open(QIODevice::ReadOnly)) return 1;
    const QByteArray expected = reference.readAll();
    const QColor color(43, 127, 222);
    const QImage original = QImage::fromData(expected);
    if (original.size() != QSize(4, 4) || original.pixelColor(0, 0) != color) return 1;

    auto* service = ModelPreviewService::getInstance();
    for (const auto* filename : {"classic-thumbnail.3mf", "zip64-thumbnail.3mf"}) {
        const QString path = fixtures.filePath(QString::fromLatin1(filename));
        mz_zip_archive archive{};
        const QByteArray encodedPath = QFile::encodeName(path);
        if (!mz_zip_reader_init_file(&archive, encodedPath.constData(), 0)) return 1;
        size_t size = 0;
        void* data = mz_zip_reader_extract_file_to_heap(
            &archive, "Metadata/thumbnail.png", &size, 0);
        const bool correct = data && size == static_cast<size_t>(expected.size()) &&
            std::memcmp(data, expected.constData(), size) == 0;
        mz_free(data);
        mz_zip_reader_end(&archive);
        if (!correct) {
            std::cerr << filename << ": extracted length " << size
                      << " must match the actual PNG length " << expected.size() << '\n';
            return 1;
        }

        service->invalidatePreview(path);
        QEventLoop loop;
        QString preview;
        const auto ready = QObject::connect(
            service, &ModelPreviewService::previewReady, &loop,
            [&](const QString& file, const QString& url) {
                if (file == path) { preview = url; loop.quit(); }
            });
        const auto failed = QObject::connect(
            service, &ModelPreviewService::previewFailed, &loop,
            [&](const QString& file, const QString& error) {
                if (file == path) { std::cerr << error.toStdString() << '\n'; loop.quit(); }
            });
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        preview = service->requestPreview(path);
        if (preview.isEmpty()) loop.exec();
        QObject::disconnect(ready);
        QObject::disconnect(failed);
        const QImage image(QUrl(preview).toLocalFile());
        service->invalidatePreview(path);
        if (image.size() != QSize(512, 512) || image.pixelColor(256, 256) != color) {
            std::cerr << filename << ": thumbnail preview was not generated correctly\n";
            return 1;
        }
    }
    std::cout << "Classic/ZIP64 extraction lengths, PNG bytes and cold-cache previews passed\n";
    return 0;
}
