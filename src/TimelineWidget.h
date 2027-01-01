#pragma once

// Filmstrip, waveform and In/Out track with a playhead. Drag across it to scrub; drag the blue
// handles to set In and Out. Port of the Mac TimelineBar.

#include <QImage>
#include <QVector>
#include <QWidget>

#include <utility>

class TimelineWidget : public QWidget
{
    Q_OBJECT
public:
    explicit TimelineWidget(QWidget *parent = nullptr);

    void setClip(int frameCount, double frameRate, bool hasAudio);
    void setPositions(int current, int inFrame, int outFrame);
    void setThumbnails(const QVector<QImage> &thumbnails);
    void setThumbnail(int index, const QImage &image);
    void setWaveform(const QVector<float> &peaks);
    /// The preview's extra volume in dB, so the strip shows the sound as it's heard.
    void setWaveformBoost(float decibels);
    /// Ranges already in the export queue for this clip (orange marks).
    void setQueuedRanges(const QVector<std::pair<int, int>> &ranges);
    /// Larger strips and handles, with room round them, for the picture-only view.
    void setFullScreenSize(bool on);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void scrubbed(int frame);
    void inDragged(int frame);
    void outDragged(int frame);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    enum class Drag { None, Scrub, In, Out, Either };

    /// Sizes in pixels. The In/Out track has a row of its own so that scrubbing can't move the handles.
    struct Sizes {
        int strip, waveform, track;
        double handle;
        double side;       // room for the edge handles
        int above, below;
    };
    static constexpr Sizes kWindowSizes{32, 26, 16, 10, 6, 0, 2};
    static constexpr Sizes kFullScreenSizes{56, 36, 20, 14, 10, 8, 14};   // below: clear of a hidden taskbar's edge

    int totalHeight() const;
    int stripsHeight() const;
    QRectF contentRect() const;
    double xForFrame(int frame) const;
    int frameAt(double x) const;
    void drawDim(QPainter &p, const QRectF &area, double selLeft, double selRight) const;

    int m_frameCount = 0;
    double m_frameRate = 0;
    bool m_hasAudio = false;
    Sizes m_sizes = kWindowSizes;
    int m_current = 0, m_in = 0, m_out = 0;
    QVector<QImage> m_thumbnails;
    QVector<float> m_waveform;
    float m_waveformBoost = 0;
    QVector<std::pair<int, int>> m_queued;
    Drag m_drag = Drag::None;
    double m_pressX = 0;
    bool m_handleMoved = false;   // the press on a handle has become a drag
    int m_dragStart = 0;          // the frame the dragged handle was on
};
