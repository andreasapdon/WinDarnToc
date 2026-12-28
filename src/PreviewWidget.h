#pragma once

#include <QImage>
#include <QTimer>
#include <QWidget>

class QLabel;

/// Shows the current decoded frame, letterboxed on black, with a short note or the clip's info over it.
class PreviewWidget : public QWidget
{
    Q_OBJECT
public:
    explicit PreviewWidget(QWidget *parent = nullptr);
    void setImage(const QImage &image);
    void setPlaceholder(const QString &text);

    /// A short message near the top of the picture that goes away by itself.
    void showNote(const QString &text);
    void hideNote();
    /// Clip Info in the top left corner, as HTML. Empty takes it away.
    void setInfo(const QString &html);
    /// The clip's rating in the bottom right corner, as HTML. Empty takes it away.
    void setBadge(const QString &html);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void placeNote();
    void placeBadge();

    QImage m_image;
    QString m_placeholder;
    QLabel *m_note = nullptr;
    QLabel *m_info = nullptr;
    QLabel *m_badge = nullptr;
    QTimer m_noteTimer;
};
