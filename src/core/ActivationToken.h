#pragma once
#include <QString>
#include <optional>

namespace putgd {
// An xdg-activation token from a tray host, launcher or the resident (#657):
// compositors issue short printable ASCII strings, so anything else is refused.
inline bool validActivationToken(const QString& token)
{
    if (token.isEmpty() || token.size() > 512) return false;
    for (const QChar c : token)
        if (c.unicode() < 0x21 || c.unicode() > 0x7e) return false;
    return true;
}
// X11 has no such tokens. There a window manager lets a window forward when the request is newer than the last press in
// the window in use. That time travels as a token too, in startup notification's form: "…_TIME<milliseconds>" (#3536).
inline QString x11ActivationToken(quint32 time) { return time ? QStringLiteral("putgd_TIME%1").arg(time) : QString(); }
inline std::optional<quint32> x11ActivationTime(const QString& token)
{
    const auto at = token.lastIndexOf(QLatin1String("_TIME"));
    bool number = false;
    const auto time = at < 0 ? 0 : token.mid(at + 5).toUInt(&number);
    return number && time ? std::optional<quint32>(time) : std::nullopt;
}
// Hyprland's global shortcuts carry no xdg-activation token, and Hyprland leaves
// misc:focus_on_activate off by default. A click or hotkey carries this marker when the
// desktop gave no token of its own (#3550); WindowActivation never puts it in XDG_ACTIVATION_TOKEN.
inline QString hyprlandActivationToken() { return QStringLiteral("putgd_hyprland"); }
inline bool isHyprlandActivationToken(const QString& token) { return token == QLatin1String("putgd_hyprland"); }
}
