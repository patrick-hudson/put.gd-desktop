#pragma once
#include "putgd/strings/tray.h"
#include <QString>
#include <optional>

namespace putgd::scrollnotice {
// The notification for a scrolling capture's warning (ScrollCaptureService::warning's
// reason): its code, as the log and agents name it, and its title. None when the
// person turned notifications off in Settings: the History row keeps the note and
// the Error log the warning, as for an upload's result (#2708, aurora 2026-12-19,
// where the notices stood still inside the next captures' region).
struct Notice { QString code, title; };
inline std::optional<Notice> forWarning(const QString& reason, bool notifications) {
    if (!notifications) return std::nullopt;
    namespace text = putgd::strings::tray::tray_controller;
    if (reason == QLatin1String("top_not_reached")) return Notice{QStringLiteral("scroll_top_not_reached"), text::scrolling_capture_incomplete()};
    if (reason == QLatin1String("lost_track")) return Notice{QStringLiteral("scroll_lost_track"), text::scrolling_capture_incomplete()};
    if (reason == QLatin1String("done")) return Notice{QStringLiteral("scroll_blank_stretch"), text::scrolling_capture_stopped()};
    if (reason == QLatin1String("mismatch")) return Notice{QStringLiteral("scroll_mismatch"), text::scrolling_capture_may_have_gaps()};
    if (reason == QLatin1String("wrong_order")) return Notice{QStringLiteral("scroll_wrong_order"), text::scrolling_capture_may_be_out_of_order()};
    if (reason == QLatin1String("found_again")) return Notice{QStringLiteral("scroll_found_again"), text::scrolling_capture_may_have_gaps()};
    return Notice{QStringLiteral("scroll_height_cap"), text::scrolling_capture_stopped()};
}
}
