#include "Theme.h"
#include <algorithm>
#include <atomic>
#include <cmath>

namespace putgd::Theme {
namespace {
// Silver uses charcoal surfaces, neutral primary actions and an amber accent,
// with a parallel off-white light
// palette (not an inversion). Active and locked text meet WCAG AA (4.5:1) on bg,
// surface, surfaceRaised and selected; inactive text meets 3:1. Accent and icons
// meet 3:1 on them. Control outlines and the icons' secondary tone meet 3:1 on
// bg, surface and surfaceRaised, and the two icon tones 3:1 against each other
// so a duotone glyph keeps its inner detail. Selected glyphs have their own
// pair, held to the same rules on the selected fill; test_theme checks both
// schemes.
const Palette dark{
 QColor(0x101012),QColor(0x18181B),QColor(0x202023),QColor(0x2A2A2E),QColor(0x343438),QColor(255,255,255,18),QColor(0x737373),
 QColor(0xF5F5F5),QColor(0xC6C6CB),QColor(0xAAAAB2),QColor(0x7B7B77),
 QColor(0xE5BF78),QColor(0xF0C887),QColor(0x24201A),QColor(0xF5F5F5),
 QColor(0x93C59B),QColor(0xE8B66D),QColor(0xE59B93),QColor(0xEFB4AE),QColor(0x29372E),QColor(0x332C22),QColor(0x3D2A29),
 QColor(0xD6D6D2),QColor(0x777773),
 QColor(0x7C7C78),
 QColor(0xF0F0EC),QColor(0x848480),
 QColor(0x2A2A2E),QColor(0x737373),QColor(0xF0524F),
 QColor(0xEAEAEC),QColor(0xF0F0EC),
};
const Palette light{
 QColor(0xE5E5E8),QColor(0xF6F6F7),QColor(0xFDFDFD),QColor(0xEEEEEF),QColor(0xE8E8EB),QColor(0,0,0,20),QColor(0x81818A),
 QColor(0x202024),QColor(0x44444B),QColor(0x606068),QColor(0x878780),
 QColor(0x855911),QColor(0x774816),QColor(0xFFFFFF),QColor(0x202024),
 QColor(0x346644),QColor(0x8F5B20),QColor(0xA44139),QColor(0x8F322B),QColor(0xDFEDE3),QColor(0xEEE5D8),QColor(0xF4E0DE),
 QColor(0x383834),QColor(0x86867E),
 QColor(0x82827B),
 QColor(0x292926),QColor(0x787874),
 QColor(0xEEEEEF),QColor(0x81818A),QColor(0xC8302B),
 QColor(0x202024),QColor(0x3A3A37),
};
struct Token {const char* name;QColor Palette::* member;};
constexpr Token table[]{
 {"well",&Palette::well},{"bg",&Palette::bg},{"surface",&Palette::surface},{"surfaceRaised",&Palette::surfaceRaised},{"selected",&Palette::selected},
 {"border",&Palette::border},{"borderStrong",&Palette::borderStrong},{"text",&Palette::text},{"textSecondary",&Palette::textSecondary},
 {"textMuted",&Palette::textMuted},{"textDisabled",&Palette::textDisabled},{"accent",&Palette::accent},{"accentHover",&Palette::accentHover},
 {"onAccent",&Palette::onAccent},{"link",&Palette::link},{"success",&Palette::success},{"warning",&Palette::warning},{"danger",&Palette::danger},
 {"dangerHover",&Palette::dangerHover},{"successSurface",&Palette::successSurface},{"warningSurface",&Palette::warningSurface},
 {"dangerSurface",&Palette::dangerSurface},{"icon",&Palette::icon},{"iconSecondary",&Palette::iconSecondary},
 {"primary",&Palette::primary},{"primaryHover",&Palette::primaryHover},
 {"lead",&Palette::lead},{"leadOutline",&Palette::leadOutline},{"live",&Palette::live},
 {"controlOutline",&Palette::controlOutline},{"iconSelected",&Palette::iconSelected},{"iconSecondarySelected",&Palette::iconSecondarySelected},
};
QColor tokenColor(const QColor& color,const Palette& values){
 if(color.alpha()==255)return color;
 const auto a=color.alphaF();return QColor::fromRgbF(color.redF()*a+values.bg.redF()*(1-a),color.greenF()*a+values.bg.greenF()*(1-a),color.blueF()*a+values.bg.blueF()*(1-a));
}
std::atomic<Scheme> active{Scheme::Dark};
double channel(double c){return c<=0.03928?c/12.92:std::pow((c+0.055)/1.055,2.4);}
double luminance(const QColor& c){return 0.2126*channel(c.redF())+0.7152*channel(c.greenF())+0.0722*channel(c.blueF());}
}
const Palette& palette(Scheme scheme){
 return scheme==Scheme::Light?light:dark;
}
const Palette& current(){return palette(active.load());}
Scheme scheme(){return active.load();}
QColor preferencePage(){return current().bg;}
QColor preferenceCard(){return current().surface;}
QColor preferenceBorder(){return current().border;}
QColor preferenceSeparator(){return current().border;}
QString name(Scheme scheme){return scheme==Scheme::Light?QStringLiteral("light"):QStringLiteral("dark");}
QJsonObject tokens(Scheme scheme){
 QJsonObject result;const auto& values=palette(scheme);
 for(const auto& token:table)result[token.name]=tokenColor(values.*token.member,values).name(QColor::HexRgb);
 return result;
}
QString stylesheet(QString qss,Scheme scheme){
 const auto& values=palette(scheme);
 for(const auto& token:table)qss.replace(QLatin1Char('%')+QLatin1String(token.name)+QLatin1Char('%'),tokenColor(values.*token.member,values).name(QColor::HexRgb));
 return qss;
}
const TrayTints& trayTints(bool lightPanel){
 const auto adjusted=[](Scheme scheme){
  const auto& p=palette(scheme);const bool lightPanel=scheme==Scheme::Light;
  const QColor panels[]= {lightPanel?QColor(0xffffff):QColor(0x141414),lightPanel?QColor(0xdedee2):QColor(0x3b3b3f)};
  const auto readable=[&](QColor color){for(int step=0;step<100&&(contrast(color,panels[0])<3.0||contrast(color,panels[1])<3.0);++step)color=lightPanel?color.darker(105):color.lighter(105);return color;};
  // Processing's blue and the upload green are the tray's own: the window palette has no blue,
  // and its success green sits too close to the idle glyph to read as finished at 16 px.
  return TrayTints{readable(p.icon),readable(p.accent),readable(lightPanel?QColor(0x2F5E9E):QColor(0x8DB4E8)),
                   readable(lightPanel?QColor(0x1F7A4A):QColor(0x62D69B)),readable(p.danger),readable(p.live)};
 };
 static const auto dark=adjusted(Scheme::Dark),light=adjusted(Scheme::Light);
 return lightPanel?light:dark;
}
bool setScheme(Scheme scheme){
 if(active.exchange(scheme)==scheme)return false;
 emit Notifier::instance().changed();
 return true;
}
double contrast(const QColor& a,const QColor& b){
 const auto x=luminance(a),y=luminance(b);
 return (std::max(x,y)+0.05)/(std::min(x,y)+0.05);
}
Notifier& Notifier::instance(){static Notifier notifier;return notifier;}
}
