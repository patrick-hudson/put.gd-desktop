#pragma once
#include <QGuiApplication>
#include <QTimer>
#include <QWindow>
#include <functional>
#include <utility>

namespace putgd::record {
// Whether a window this process asked to come forward did (#3156). A Wayland desktop may keep it behind the
// window in use, and only the keyboard focus tells: behind(true) when no window of this process has it waitMs
// after watch(), then behind(false) once one gets it. Nothing is said about a window that came forward in time.
class RaiseWatch final : public QObject {
public:
    explicit RaiseWatch(std::function<void(bool)> behind, int waitMs = 1000) : behind_(std::move(behind)) {
        wait_.setSingleShot(true);
        wait_.setInterval(waitMs);
        connect(&wait_, &QTimer::timeout, this, [this] { said_ = true; behind_(true); });
        if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
            connect(app, &QGuiApplication::focusWindowChanged, this, [this](QWindow* window) {
                if (!window) return;
                wait_.stop();
                if (std::exchange(said_, false)) behind_(false);
            });
    }
    void watch() { if (!QGuiApplication::focusWindow()) wait_.start(); }

private:
    std::function<void(bool)> behind_;
    QTimer wait_;
    bool said_ = false;
};
}
