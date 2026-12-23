#pragma once
#include "ui/WindowActivation.h"
#include <QGuiApplication>
#include <QTimer>
#include <QWindow>
#include <functional>
#include <utility>

namespace putgd::record {
// Whether a window this process asked to come forward did (#3156). A desktop may keep it behind the window in
// use, and only the keyboard focus tells: behind(true) when no window of this process has it waitMs after
// watch(), then behind(false) once one gets it. Nothing is said about a window that came forward in time.
class RaiseWatch final : public QObject {
public:
    explicit RaiseWatch(std::function<void(bool)> behind, int waitMs = 1000) : behind_(std::move(behind)) {
        wait_.setSingleShot(true);
        wait_.setInterval(waitMs);
        connect(&wait_, &QTimer::timeout, this, [this] {
            if (hasActiveWindow()) { cameForward(); return; }
            if (std::exchange(asked_, false)) { said_ = true; behind_(true); }
            // X11: Qt already took the window for focused, so its signal won't come (#3536). Look again until it is.
            if (QGuiApplication::platformName() == QLatin1String("xcb")) wait_.start();
        });
        if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
            connect(app, &QGuiApplication::focusWindowChanged, this, [this](QWindow* window) {
                if (window && hasActiveWindow()) cameForward();
            });
    }
    void watch() {
        if (hasActiveWindow()) return;
        asked_ = true;
        wait_.start();
    }

private:
    void cameForward() {
        wait_.stop();
        asked_ = false;
        if (std::exchange(said_, false)) behind_(false);
    }
    std::function<void(bool)> behind_;
    QTimer wait_;
    bool asked_ = false;
    bool said_ = false;
};
}
