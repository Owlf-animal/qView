#ifndef QVIMAGEITEM_H
#define QVIMAGEITEM_H

#include <memory>
#include <QColorSpace>
#include <QGraphicsPixmapItem>
#include <QImage>
#include <QObject>
#include <QTimer>
#include <QTransform>

// The image being displayed. An SVG is rasterized once when it's loaded, which is all that's needed
// to zoom and pan smoothly but looks blurry when enlarged. So whenever the view changes, the visible
// part is redrawn from the vector data in the background and takes the place of the pixmap.
class QVImageItem : public QObject, public QGraphicsPixmapItem
{
    Q_OBJECT

public:
    QVImageItem();
    ~QVImageItem() override;

    // Pass an empty path if the image isn't an SVG
    void setSvg(const QString &filePath, const QColorSpace &targetColorSpace = {});

    // Whether everything visible is currently drawn from vector data
    bool isShowingVector() const { return isDetailCurrent; }

    // Rounds in a way that the size doesn't depend on the position
    static QRect snapToPixels(const QRectF &rect) { return {rect.topLeft().toPoint(), rect.size().toSize()}; }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget) override;

private:
    struct Document;

    struct Detail
    {
        QImage image;
        // Maps the whole SVG as a 1x1 square to screen pixels, as it was when this was requested
        QTransform toDevice;
        // The screen pixels covered by the image
        QRectF area;
        // Whether the image has one pixel for each screen pixel
        bool isFullResolution = false;
    };

    void requestDetail();
    static Detail renderDetail(Document &document, const QTransform &toDevice, const QRect &visibleRect);

    std::shared_ptr<Document> document;
    Detail detail;
    bool isDetailCurrent {false};

    // What the last paint needed
    QTransform wantedToDevice;
    QRect wantedRect;

    QTimer requestTimer;
    std::shared_ptr<int> lifetimeToken = std::make_shared<int>(0);
};

#endif // QVIMAGEITEM_H
