#include "qvimageitem.h"
#include "embedsession.h"
#include "qvimagecore.h"
#include <algorithm>
#include <cmath>
#include <QCoreApplication>
#include <QFile>
#include <QPainter>
#include <QRegularExpression>
#include <QSvgRenderer>
#include <QThreadPool>
#include <QWidget>

struct QVImageItem::Document
{
    // Set once
    QString filePath;
    QColorSpace targetColorSpace;

    // Only used by the render job, and there is never more than one at a time per document
    std::unique_ptr<QSvgRenderer> renderer;
    bool needsSizeLimit = false;

    // Only used by the main thread
    bool isRendering = false;
    bool isUnsupported = false;
};

QVImageItem::QVImageItem()
{
    requestTimer.setSingleShot(true);
    requestTimer.setInterval(60);
    connect(&requestTimer, &QTimer::timeout, this, &QVImageItem::requestDetail);
}

QVImageItem::~QVImageItem()
{
    lifetimeToken.reset();
}

void QVImageItem::setSvg(const QString &filePath, const QColorSpace &targetColorSpace)
{
    requestTimer.stop();
    detail = {};
    isDetailCurrent = false;
    document.reset();
    if (!filePath.isEmpty())
    {
        document = std::make_shared<Document>();
        document->filePath = filePath;
        document->targetColorSpace = targetColorSpace;
    }
    update();
}

void QVImageItem::paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget)
{
    if (!document || document->isUnsupported || !widget)
    {
        QGraphicsPixmapItem::paint(painter, option, widget);
        return;
    }

    // Work in physical pixels, so that what was rendered for one pixel ends up on that same pixel
    const QRectF bounds = boundingRect();
    const QTransform worldTransform = painter->worldTransform();
    const QTransform widgetToDevice = worldTransform.inverted() * painter->deviceTransform();
    const QRectF exactRect = painter->deviceTransform().mapRect(bounds);
    const QRect imageRect = snapToPixels(exactRect);
    const QTransform toDevice = QTransform::fromScale(bounds.width(), bounds.height()) * painter->deviceTransform() *
        QTransform::fromTranslate(-exactRect.x(), -exactRect.y()) *
        QTransform::fromScale(imageRect.width() / exactRect.width(), imageRect.height() / exactRect.height()) *
        QTransform::fromTranslate(imageRect.x(), imageRect.y());
    const QRect visibleRect = widgetToDevice.mapRect(QRectF(widget->rect())).toAlignedRect().intersected(imageRect);

    wantedToDevice = toDevice;
    wantedRect = visibleRect;
    isDetailCurrent = !detail.image.isNull() && detail.toDevice == toDevice && detail.area.contains(visibleRect);
    if (!isDetailCurrent && !visibleRect.isEmpty() && !document->isRendering && !requestTimer.isActive())
        requestTimer.start();

    if (detail.image.isNull())
    {
        QGraphicsPixmapItem::paint(painter, option, widget);
        return;
    }

    // If the view has changed since, reuse the part that's still visible until the next one is ready.
    // The two never overlap because that would show through in translucent areas.
    const QTransform change = detail.toDevice.inverted() * toDevice;
    const bool isJustMoved = detail.isFullResolution && change.m12() == 0 && change.m21() == 0 &&
        std::abs(change.m11() - 1.0) < 1e-9 && std::abs(change.m22() - 1.0) < 1e-9 &&
        std::abs(change.dx() - std::round(change.dx())) < 0.01 && std::abs(change.dy() - std::round(change.dy())) < 0.01;
    const QRect detailRect = isJustMoved ?
        detail.area.toRect().translated(qRound(change.dx()), qRound(change.dy())) :
        change.mapRect(detail.area).toRect();

    painter->save();
    painter->resetTransform();
    painter->setWorldTransform(painter->deviceTransform().inverted());
    if (!detailRect.contains(visibleRect))
    {
        painter->save();
        painter->setClipRegion(QRegion(visibleRect).subtracted(detailRect), Qt::IntersectClip);
        painter->setWorldTransform(worldTransform);
        QGraphicsPixmapItem::paint(painter, option, widget);
        painter->restore();
    }
    painter->setClipRect(detailRect, Qt::IntersectClip);
    if (isJustMoved)
    {
        painter->drawImage(detailRect.topLeft(), detail.image);
    }
    else
    {
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        painter->setWorldTransform(change, true);
        painter->drawImage(detail.area, detail.image);
    }
    painter->restore();
}

void QVImageItem::requestDetail()
{
    if (!document || document->isRendering || document->isUnsupported)
        return;

    document->isRendering = true;
    QThreadPool::globalInstance()->start(
        [this, weakLifetime = std::weak_ptr<int>(lifetimeToken), document = document, toDevice = wantedToDevice, visibleRect = wantedRect, fileUseToken = EmbedSession::getFileUseToken()]() {
            Detail result = renderDetail(*document, toDevice, visibleRect);
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [this, weakLifetime, document, result = std::move(result)]() {
                    if (!weakLifetime.lock())
                        return;
                    document->isRendering = false;
                    document->isUnsupported = result.image.isNull();
                    if (document != this->document)
                        return;
                    detail = result;
                    update();
                },
                Qt::QueuedConnection
            );
        }
    );
}

QVImageItem::Detail QVImageItem::renderDetail(Document &document, const QTransform &toDevice, const QRect &visibleRect)
{
    if (!document.renderer)
    {
        document.renderer = std::make_unique<QSvgRenderer>();
        // Jobs can run on different threads, so don't belong to any of them
        document.renderer->moveToThread(nullptr);
        document.renderer->setOptions(QtSvg::DisableAnimations);

        QFile file(document.filePath);
        if (!file.open(QIODevice::ReadOnly) || !document.renderer->load(document.filePath) || document.renderer->defaultSize().isEmpty())
            return {};

        // Qt draws some features by way of a temporary image that's as big as the element is at the
        // current zoom level, even if just a corner of it is visible. Filters are also very slow at
        // that, so stay with the pixmap if there are any. For the others it's enough to limit the size.
        const QString content = QString::fromLatin1(file.readAll());
        static const QRegularExpression filterRegex("\\bfilter\\s*[=:]\\s*[\"']?\\s*url");
        static const QRegularExpression layerRegex("<(\\w+:)?(mask|pattern)\\b|mix-blend-mode");
        // Translucency only matters if it applies to several shapes together, so not if it's just
        // specified for a single one. There's no telling which ones a style sheet refers to though.
        static const QRegularExpression groupOpacityRegex("<(\\w+:)?(g|use)(?=\\s)[^>]*[^-\\w]opacity\\s*[=:]|\\{[^}]*[^-\\w]opacity\\s*:");
        static const QRegularExpression opacityRegex("[^-\\w]opacity\\s*[=:]");
        static const QRegularExpression markerRegex("\\bmarker(-start|-mid|-end)?\\s*[=:]");
        const bool isCompressed = content.startsWith("\x1f\x8b");
        if (filterRegex.match(content).hasMatch())
            return {};
        document.needsSizeLimit = isCompressed || layerRegex.match(content).hasMatch() || groupOpacityRegex.match(content).hasMatch() ||
            (markerRegex.match(content).hasMatch() && opacityRegex.match(content).hasMatch());
    }

    const qreal maxArea = 32 * 1000 * 1000;
    const qreal scale = document.needsSizeLimit ? std::min(std::sqrt(maxArea / std::abs(toDevice.determinant())), 1.0) : 1.0;
    const QTransform reduction = QTransform::fromScale(scale, scale);
    const QRect imageRect = reduction.mapRect(QRectF(visibleRect)).toAlignedRect();

    QImage image(imageRect.size(), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.fill(Qt::transparent);
    const QSizeF size = document.renderer->defaultSize();
    QPainter painter(&image);
    painter.setTransform(QTransform::fromScale(1 / size.width(), 1 / size.height()) * toDevice * reduction * QTransform::fromTranslate(-imageRect.x(), -imageRect.y()));
    document.renderer->render(&painter, QRectF(QPointF(), size));
    painter.end();
    QVImageCore::handleColorSpaceConversion(image, document.targetColorSpace);

    return {image, toDevice, reduction.inverted().mapRect(QRectF(imageRect)), scale == 1.0};
}
