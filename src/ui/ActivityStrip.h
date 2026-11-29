#pragma once
#include <QElapsedTimer>
#include <QJsonObject>
#include <QString>
#include <QTimer>
#include <QWidget>

namespace putgd::Ui {
// #2149: a page-top strip that says what put.gd is waiting for, with a gold
// orbit and an indeterminate track under the words. It opens and closes by
// growing and collapsing its own height, so content below slides instead of
// jumping, and the gap under it belongs to the strip. Its host decides when
// it runs; nothing here knows what is being loaded.
//
// Motion follows the style's animation hint (and reduced motion on Qt 6.12+):
// without it the strip appears and goes at once and holds a still frame.
class ActivityStrip final : public QWidget {
    Q_OBJECT
public:
    explicit ActivityStrip(QWidget* parent = nullptr);
    // Runs the strip with this line, or changes the line while it runs.
    void start(const QString& text);
    // Fades and collapses the strip; at once when it can't be seen or when asked
    // (what it said no longer belongs to the page under it).
    void stop(bool immediately = false);
    bool active() const { return active_; }
    QString text() const { return text_; }
    // What an agent reads: active, text, and whether it is on screen now.
    QJsonObject state() const;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
protected:
    void paintEvent(QPaintEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void changeEvent(QEvent*) override;
private:
    qreal now() const;
    qreal elapsed() const;
    qreal revealed() const;
    int fullHeight() const;
    void tick();
    void retarget(qreal target, qreal duration);
    bool animated() const;
    bool active_ = false;
    QString text_;
    QElapsedTimer clock_;
    QTimer frame_;
    // The reveal runs from revealFrom_ to revealTo_ over revealFor_ seconds after revealAt_.
    qreal revealFrom_ = 0, revealTo_ = 0, revealAt_ = 0, revealFor_ = 0;
    qreal startedAt_ = 0;
};
}
