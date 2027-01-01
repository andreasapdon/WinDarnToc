#include "TimelineWidget.h"

#include "Waveform.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>

#include <cmath>

namespace {
constexpr int kGap = 4;
constexpr double kDragStarts = 3;   // pixels: a click that slips less than this is still a click
}

TimelineWidget::TimelineWidget(QWidget *parent) : QWidget(parent)
{
    setMouseTracking(false);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setToolTip(tr("Drag across the strip to scrub. Drag the blue handles to set In and Out."));
}

void TimelineWidget::setClip(int frameCount, double frameRate, bool hasAudio)
{
    m_frameCount = frameCount;
    m_frameRate = frameRate;
    m_hasAudio = hasAudio;
    m_drag = Drag::None;
    m_thumbnails.clear();
    m_waveform.clear();
    m_queued.clear();
    setFixedHeight(totalHeight());
    update();
}

void TimelineWidget::setPositions(int current, int inFrame, int outFrame)
{
    if (current == m_current && inFrame == m_in && outFrame == m_out)
        return;
    m_current = current;
    m_in = inFrame;
    m_out = outFrame;
    update();
}

void TimelineWidget::setThumbnails(const QVector<QImage> &thumbnails) { m_thumbnails = thumbnails; update(); }

void TimelineWidget::setThumbnail(int index, const QImage &image)
{
    if (index >= 0 && index < m_thumbnails.size()) {
        m_thumbnails[index] = image;
        update();
    }
}

void TimelineWidget::setWaveform(const QVector<float> &peaks) { m_waveform = peaks; update(); }
void TimelineWidget::setWaveformBoost(float decibels) { m_waveformBoost = decibels; update(); }
void TimelineWidget::setQueuedRanges(const QVector<std::pair<int, int>> &ranges) { m_queued = ranges; update(); }

int TimelineWidget::stripsHeight() const
{
    return m_hasAudio ? m_sizes.strip + kGap + m_sizes.waveform : m_sizes.strip;
}

int TimelineWidget::totalHeight() const
{
    return m_sizes.above + stripsHeight() + kGap + m_sizes.track + m_sizes.below;
}

void TimelineWidget::setFullScreenSize(bool on)
{
    m_sizes = on ? kFullScreenSizes : kWindowSizes;
    m_drag = Drag::None;
    setFixedHeight(totalHeight());
    update();
}

QSize TimelineWidget::sizeHint() const { return {800, totalHeight()}; }
QSize TimelineWidget::minimumSizeHint() const { return {200, totalHeight()}; }

QRectF TimelineWidget::contentRect() const
{
    return QRectF(m_sizes.side, 0, std::max(width() - 2 * m_sizes.side, 1.0), totalHeight());
}

double TimelineWidget::xForFrame(int frame) const
{
    const QRectF r = contentRect();
    return r.left() + double(frame) / double(std::max(m_frameCount, 1)) * r.width();
}

int TimelineWidget::frameAt(double x) const
{
    const QRectF r = contentRect();
    const int span = std::max(m_frameCount, 1);
    return std::clamp(int((x - r.left()) / r.width() * span), 0, span - 1);
}

void TimelineWidget::drawDim(QPainter &p, const QRectF &area, double selLeft, double selRight) const
{
    const QColor dim(0, 0, 0, 140);
    if (selLeft > area.left())
        p.fillRect(QRectF(area.left(), area.top(), selLeft - area.left(), area.height()), dim);
    if (selRight < area.right())
        p.fillRect(QRectF(selRight, area.top(), area.right() - selRight, area.height()), dim);
}

void TimelineWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(0, m_sizes.above);
    const QRectF r = contentRect();
    const QColor accent = palette().color(QPalette::Highlight);
    if (m_frameCount <= 0) {
        p.setPen(Qt::NoPen);
        p.setBrush(palette().color(QPalette::Mid));
        p.drawRoundedRect(QRectF(r.left(), stripsHeight() + kGap, r.width(), m_sizes.track), 4, 4);
        return;
    }
    const int span = std::max(m_frameCount, 1);
    const double selLeft = xForFrame(m_in);
    const double selRight = xForFrame(m_out + 1);

    // Filmstrip
    const QRectF strip(r.left(), 0, r.width(), m_sizes.strip);
    {
        QPainterPath clip;
        clip.addRoundedRect(strip, 4, 4);
        p.save();
        p.setClipPath(clip);
        p.fillRect(strip, QColor(0, 0, 0, 153));
        const int n = std::max(int(m_thumbnails.size()), 1);
        const double cellWidth = strip.width() / n;
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        for (int i = 0; i < m_thumbnails.size(); i++) {
            const QRectF cell(strip.left() + i * cellWidth, strip.top(), cellWidth, strip.height());
            const QImage &image = m_thumbnails[i];
            if (image.isNull()) {
                p.fillRect(cell, QColor(255, 255, 255, 10));
                continue;
            }
            // Aspect fill: crop the image to the cell's shape.
            const double cellAspect = cell.width() / cell.height();
            const double imageAspect = double(image.width()) / image.height();
            QRectF source(0, 0, image.width(), image.height());
            if (imageAspect > cellAspect) {
                const double w = image.height() * cellAspect;
                source = QRectF((image.width() - w) / 2, 0, w, image.height());
            } else {
                const double h = image.width() / cellAspect;
                source = QRectF(0, (image.height() - h) / 2, image.width(), h);
            }
            p.drawImage(cell, image, source);
        }
        drawDim(p, strip, selLeft, selRight);
        p.restore();
    }

    // Waveform: one column per pixel, louder is taller, red marks clipping in the recording.
    if (m_hasAudio) {
        const QRectF wave(r.left(), m_sizes.strip + kGap, r.width(), m_sizes.waveform);
        QPainterPath clip;
        clip.addRoundedRect(wave, 4, 4);
        p.save();
        p.setClipPath(clip);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(wave, QColor(0, 0, 0, 153));
        const double mid = wave.center().y();
        p.fillRect(QRectF(wave.left(), mid - 0.5, wave.width(), 1), QColor(0, 200, 0, 64));
        const int n = m_waveform.size();
        const int columns = int(wave.width());
        if (n > 0 && columns > 0) {
            for (int col = 0; col < columns; col++) {
                const int lo = int(qint64(col) * n / columns);
                const int hi = std::min(std::max(int(qint64(col + 1) * n / columns), lo + 1), n);
                float peak = 0;
                for (int b = lo; b < hi; b++)
                    peak = std::max(peak, m_waveform[b]);
                if (peak <= 0)
                    continue;
                const double h = std::max(double(Waveform::displayLevel(peak, m_waveformBoost)) * wave.height(), 1.0);
                p.fillRect(QRectF(wave.left() + col, mid - h / 2, 1, h),
                           peak >= 0.98f ? QColor(230, 40, 40) : QColor(40, 200, 40, 217));
            }
        }
        drawDim(p, wave, selLeft, selRight);
        p.restore();
    }

    // Track
    const QRectF track(r.left(), stripsHeight() + kGap, r.width(), m_sizes.track);
    p.setPen(Qt::NoPen);
    p.setBrush(palette().color(QPalette::Mid));
    p.drawRoundedRect(track, 4, 4);
    QColor selection = accent;
    selection.setAlpha(90);
    p.fillRect(QRectF(selLeft, track.top(), std::max(selRight - selLeft, 2.0), track.height()), selection);

    // Ticks: smallest "nice" interval at least 60 px apart.
    if (m_frameRate > 0 && span > 1) {
        p.setRenderHint(QPainter::Antialiasing, false);
        const double seconds = span / m_frameRate;
        const double pxPerSecond = track.width() / seconds;
        const double steps[] = {0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600};
        double major = 600;
        for (double s : steps)
            if (s * pxPerSecond >= 60) { major = s; break; }
        const double minor = major / 5;
        for (double t = 0; t <= seconds; t += minor) {
            const double px = track.left() + t * pxPerSecond;
            const bool isMajor = std::abs(std::remainder(t, major)) < minor / 2;
            const double h = isMajor ? track.height() * 0.5 : track.height() * 0.25;
            p.fillRect(QRectF(px, track.bottom() - h, 1, h), QColor(255, 255, 255, isMajor ? 128 : 64));
        }
        p.setRenderHint(QPainter::Antialiasing);
    }

    // Queued ranges
    for (const auto &range : m_queued) {
        const double x0 = xForFrame(range.first), x1 = xForFrame(range.second + 1);
        p.fillRect(QRectF(x0, track.bottom() - 4, std::max(x1 - x0, 2.0), 4), QColor(255, 150, 0));
    }

    // Handles
    const auto drawHandle = [&](double x) {
        const QRectF h(x - m_sizes.handle / 2, track.top(), m_sizes.handle, track.height());
        QPainterPath path;
        path.addRoundedRect(h, 3, 3);
        p.setBrush(accent);
        p.drawPath(path);
        p.fillRect(QRectF(h.center().x() - 0.5, h.top() + h.height() * 0.25, 1, h.height() * 0.5), QColor(255, 255, 255, 204));
    };
    drawHandle(selLeft);
    drawHandle(selRight);

    // Playhead across strips and track
    const double px = xForFrame(m_current) + r.width() / span / 2 - 1;
    p.fillRect(QRectF(px, 0, 2, track.bottom()), Qt::white);
}

void TimelineWidget::mousePressEvent(QMouseEvent *event)
{
    if (m_frameCount <= 0 || event->button() != Qt::LeftButton)
        return;
    const double x = event->position().x(), y = event->position().y() - m_sizes.above;
    const double trackTop = stripsHeight() + kGap;
    if (y < 0 || y >= trackTop + m_sizes.track)
        return;   // the room above and below
    m_pressX = x;
    m_handleMoved = false;
    m_drag = Drag::Scrub;
    if (y >= trackTop) {
        const double inX = xForFrame(m_in), outX = xForFrame(m_out + 1);
        const double dIn = std::abs(x - inX), dOut = std::abs(x - outX);
        if (std::min(dIn, dOut) <= m_sizes.handle) {
            // When the handles overlap, one hides the other and may have no room to move, so the way
            // the drag sets off picks between them.
            m_drag = outX - inX < m_sizes.handle ? Drag::Either : dIn <= dOut ? Drag::In : Drag::Out;
            return;   // a click on a handle changes nothing
        }
    }
    emit scrubbed(frameAt(x));
}

void TimelineWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (!(event->buttons() & Qt::LeftButton))
        m_drag = Drag::None;
    const double x = event->position().x();
    if (m_drag == Drag::Scrub)
        emit scrubbed(frameAt(x));
    if (m_drag == Drag::Scrub || m_drag == Drag::None)
        return;

    // A handle moves as far as the mouse does, wherever on it the drag began.
    const double moved = x - m_pressX;
    if (!m_handleMoved) {
        if (std::abs(moved) < kDragStarts)
            return;
        m_handleMoved = true;
        if (m_drag == Drag::Either)
            m_drag = moved < 0 ? Drag::In : Drag::Out;
        m_dragStart = m_drag == Drag::In ? m_in : m_out;
    }
    const int frame = m_dragStart + int(std::lround(moved / contentRect().width() * m_frameCount));
    if (m_drag == Drag::In)
        emit inDragged(frame);
    else
        emit outDragged(frame);
}

void TimelineWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        m_drag = Drag::None;
}
