#include "PreviewWidget.h"

#include <QLabel>
#include <QPainter>

PreviewWidget::PreviewWidget(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(320, 60);   // low enough for the whole window to fit a small screen with the queue open
    setAttribute(Qt::WA_OpaquePaintEvent);

    const auto overlay = [this](const QString &style) {
        auto *label = new QLabel(this);
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
        label->setStyleSheet(style);
        label->hide();
        return label;
    };
    m_note = overlay(QStringLiteral("background: rgba(0, 0, 0, 153); color: white; border-radius: 16px; "
                                    "padding: 6px 16px; font-size: 13pt; font-weight: 600;"));
    m_note->setTextFormat(Qt::PlainText);
    m_info = overlay(QStringLiteral("background: rgba(0, 0, 0, 191); color: white; border-radius: 12px; padding: 16px;"));
    m_info->setTextFormat(Qt::RichText);
    m_badge = overlay(QStringLiteral("background: rgba(0, 0, 0, 153); color: white; border-radius: 14px; "
                                     "padding: 4px 12px; font-size: 13pt;"));
    m_badge->setTextFormat(Qt::RichText);

    m_noteTimer.setSingleShot(true);
    m_noteTimer.setInterval(1500);
    connect(&m_noteTimer, &QTimer::timeout, this, &PreviewWidget::hideNote);
}

void PreviewWidget::showNote(const QString &text)
{
    m_note->setText(text);
    placeNote();
    m_note->show();
    m_note->raise();
    m_noteTimer.start();
}

void PreviewWidget::hideNote()
{
    m_noteTimer.stop();
    m_note->hide();
}

void PreviewWidget::placeNote()
{
    m_note->resize(m_note->sizeHint().boundedTo(QSize(width(), height())));
    m_note->move((width() - m_note->width()) / 2, 40);
}

void PreviewWidget::setInfo(const QString &html)
{
    m_info->setVisible(!html.isEmpty());
    if (html.isEmpty())
        return;
    m_info->setText(html);
    m_info->adjustSize();
    m_info->move(40, 40);
}

void PreviewWidget::setBadge(const QString &html)
{
    m_badge->setVisible(!html.isEmpty());
    if (html.isEmpty())
        return;
    m_badge->setText(html);
    placeBadge();
}

void PreviewWidget::placeBadge()
{
    m_badge->adjustSize();
    m_badge->move(width() - m_badge->width() - 14, height() - m_badge->height() - 14);
}

void PreviewWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_note->isVisible())
        placeNote();
    if (!m_badge->isHidden())
        placeBadge();
}

void PreviewWidget::setImage(const QImage &image)
{
    m_image = image;
    update();
}

void PreviewWidget::setPlaceholder(const QString &text)
{
    m_placeholder = text;
    update();
}

void PreviewWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), Qt::black);
    if (m_image.isNull()) {
        p.setPen(QColor(160, 160, 160));
        p.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, m_placeholder);
        return;
    }
    QSize fitted = m_image.size().scaled(size(), Qt::KeepAspectRatio);
    QRect target(QPoint(0, 0), fitted);
    target.moveCenter(rect().center());
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(target, m_image);
}
