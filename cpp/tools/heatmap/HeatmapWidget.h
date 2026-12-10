#pragma once

#include <QImage>
#include <QWidget>

/// A nearest-neighbour painted matrix: one QImage frame, scaled to the widget.
class HeatmapWidget : public QWidget {
    Q_OBJECT
public:
    explicit HeatmapWidget(QWidget *parent = nullptr);
    void setFrame(const QImage &frame);
    void clear();
    QSize frameSize() const;

signals:
    void painted(qint64 elapsedMs);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QImage m_frame;
};
