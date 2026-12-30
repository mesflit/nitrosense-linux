#pragma once

#include <bamboo/ui/color.hpp>
#include <bamboo/ui/theme.hpp>

#include <string>
#include <string_view>

namespace nitrosense {

struct NitroPalette {
    bool dark = true;

    // Neutral surfaces
    bamboo::Color bg{};
    bamboo::Color sidebar{};
    bamboo::Color surface{};
    bamboo::Color surface_alt{};
    bamboo::Color surface_hover{};

    // Text
    bamboo::Color fg{};
    bamboo::Color fg_muted{};

    // Borders & focus (all verified >= 3.0:1 against adjacent surface)
    bamboo::Color border{};
    bamboo::Color border_subtle{};
    bamboo::Color focus{};

    // Single deliberate Nitro Crimson accent
    bamboo::Color accent{};
    bamboo::Color accent_hover{};
    bamboo::Color accent_fg{};
    bamboo::Color accent_soft{};
    bamboo::Color accent_line{};

    // Telemetry & semantic status (paired with text labels, never color-only)
    bamboo::Color ok{};
    bamboo::Color ok_soft{};
    bamboo::Color warn{};
    bamboo::Color err{};
    bamboo::Color err_soft{};
    bamboo::Color chart_cpu{};
    bamboo::Color chart_gpu{};
    bamboo::Color chart_sys{};

    // Hex string equivalents for component typed props
    std::string hex_bg;
    std::string hex_surface;
    std::string hex_surface_alt;
    std::string hex_fg;
    std::string hex_fg_muted;
    std::string hex_border;
    std::string hex_accent;
    std::string hex_accent_hover;
    std::string hex_accent_fg;
    std::string hex_accent_soft;
    std::string hex_accent_line;
    std::string hex_focus;
};

inline NitroPalette dark_palette() {
    NitroPalette p;
    p.dark = true;
    p.bg            = bamboo::rgb(0x0D0E11);
    p.sidebar       = bamboo::rgb(0x111317);
    p.surface       = bamboo::rgb(0x16181D);
    p.surface_alt   = bamboo::rgb(0x1F222A);
    p.surface_hover = bamboo::rgb(0x262A34);

    p.fg            = bamboo::rgb(0xF3F4F6);
    p.fg_muted      = bamboo::rgb(0xA8AEBC);

    p.border        = bamboo::rgb(0x6D7382);
    p.border_subtle = bamboo::rgb(0x2B2F3A);
    p.focus         = bamboo::rgb(0xFF8A2B);

    p.accent        = bamboo::rgb(0xC81024);
    p.accent_hover  = bamboo::rgb(0xDF182F);
    p.accent_fg     = bamboo::rgb(0xFFFFFF);
    p.accent_soft   = bamboo::rgb(0x2D1217);
    p.accent_line   = bamboo::rgb(0xFF4D60);

    p.ok            = bamboo::rgb(0x3ED683);
    p.ok_soft       = bamboo::rgb(0x12261C);
    p.warn          = bamboo::rgb(0xFFA73B);
    p.err           = bamboo::rgb(0xFF4D60);
    p.err_soft      = bamboo::rgb(0x2D1217);

    p.chart_cpu     = bamboo::rgb(0xFF4D60);
    p.chart_gpu     = bamboo::rgb(0xFFA73B);
    p.chart_sys     = bamboo::rgb(0x60C0FF);

    p.hex_bg          = "#0D0E11";
    p.hex_surface     = "#16181D";
    p.hex_surface_alt = "#1F222A";
    p.hex_fg          = "#F3F4F6";
    p.hex_fg_muted    = "#A8AEBC";
    p.hex_border      = "#6D7382";
    p.hex_accent      = "#C81024";
    p.hex_accent_hover = "#DF182F";
    p.hex_accent_fg   = "#FFFFFF";
    p.hex_accent_soft = "#2D1217";
    p.hex_accent_line = "#FF4D60";
    p.hex_focus       = "#FF8A2B";
    return p;
}

inline NitroPalette light_palette() {
    NitroPalette p;
    p.dark = false;
    p.bg            = bamboo::rgb(0xF3F4F7);
    p.sidebar       = bamboo::rgb(0xE8EAF0);
    p.surface       = bamboo::rgb(0xFFFFFF);
    p.surface_alt   = bamboo::rgb(0xEAECEF);
    p.surface_hover = bamboo::rgb(0xDFE2E8);

    p.fg            = bamboo::rgb(0x121318);
    p.fg_muted      = bamboo::rgb(0x4B505E);

    p.border        = bamboo::rgb(0x717684);
    p.border_subtle = bamboo::rgb(0xCFD3DD);
    p.focus         = bamboo::rgb(0xB50D20);

    p.accent        = bamboo::rgb(0xB50D20);
    p.accent_hover  = bamboo::rgb(0x980A1A);
    p.accent_fg     = bamboo::rgb(0xFFFFFF);
    p.accent_soft   = bamboo::rgb(0xFDECEF);
    p.accent_line   = bamboo::rgb(0xB50D20);

    p.ok            = bamboo::rgb(0x157347);
    p.ok_soft       = bamboo::rgb(0xE6F4EC);
    p.warn          = bamboo::rgb(0x9E5200);
    p.err           = bamboo::rgb(0xB50D20);
    p.err_soft      = bamboo::rgb(0xFDECEF);

    p.chart_cpu     = bamboo::rgb(0xB50D20);
    p.chart_gpu     = bamboo::rgb(0x9E5200);
    p.chart_sys     = bamboo::rgb(0x0B5FA5);

    p.hex_bg          = "#F3F4F7";
    p.hex_surface     = "#FFFFFF";
    p.hex_surface_alt = "#EAECEF";
    p.hex_fg          = "#121318";
    p.hex_fg_muted    = "#4B505E";
    p.hex_border      = "#717684";
    p.hex_accent      = "#B50D20";
    p.hex_accent_hover = "#980A1A";
    p.hex_accent_fg   = "#FFFFFF";
    p.hex_accent_soft = "#FDECEF";
    p.hex_accent_line = "#B50D20";
    p.hex_focus       = "#B50D20";
    return p;
}

inline NitroPalette get_palette(bool dark) {
    return dark ? dark_palette() : light_palette();
}

inline bamboo::Theme make_bamboo_theme(bool dark) {
    const NitroPalette p = get_palette(dark);
    bamboo::Theme t = dark ? bamboo::Theme::dark() : bamboo::Theme::light();
    t.bg          = p.bg;
    t.surface     = p.surface;
    t.surface_alt = p.surface_alt;
    t.fg          = p.fg;
    t.fg_muted    = p.fg_muted;
    t.border      = p.border;
    t.primary     = p.accent;
    t.primary_fg  = p.accent_fg;
    t.danger      = p.err;
    t.success     = p.ok;

    t.radius_xs    = 4.0f;
    t.radius_sm    = 6.0f;
    t.radius_md    = 8.0f;
    t.radius_lg    = 12.0f;
    t.radius_panel = 10.0f;
    t.radius_input = 6.0f;

    t.scrollbar_thumb       = dark ? bamboo::rgba(0xA8AEBC, 90) : bamboo::rgba(0x4B505E, 95);
    t.scrollbar_thumb_hover = dark ? bamboo::rgba(0xF3F4F6, 150) : bamboo::rgba(0x121318, 150);
    t.scrollbar_track       = bamboo::colors::transparent;
    t.shadow_color          = dark ? bamboo::rgba(0x000000, 140) : bamboo::rgba(0x121318, 45);
    return t;
}

// Existing NitroSense Linux SVG brand mark (desktop/nitrosense.svg)
inline constexpr std::string_view kNitroBrandSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128" width="128" height="128">
  <rect x="6" y="6" width="116" height="116" rx="24" fill="#14161B" stroke="#C81024" stroke-width="6"/>
  <path d="M34 94 L34 34 L50 34 L78 73 L78 34 L94 34 L94 94 L78 94 L50 55 L50 94 Z" fill="#E51A2E"/>
  <path d="M22 28 L42 20 L42 24 L26 30 Z" fill="#FF4D60"/>
  <path d="M106 100 L86 108 L86 104 L102 98 Z" fill="#FF4D60"/>
</svg>
)svg";

// Precision monochrome navigation glyphs (2px stroke, sharp geometric language)
inline constexpr std::string_view kIconCockpitSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square" stroke-linejoin="miter">
  <path d="M4 17 A8 8 0 1 1 20 17"/>
  <path d="M12 14 L16.5 9.5"/>
  <circle cx="12" cy="14" r="1.5" fill="currentColor" stroke="none"/>
</svg>
)svg";

inline constexpr std::string_view kIconFanSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round">
  <circle cx="12" cy="12" r="2.2"/>
  <path d="M12 9.8 C12 5.5 16.5 4 17.5 7.5 C18 9.2 15.5 10.5 13.8 10.8"/>
  <path d="M14.2 12 C18.5 12 20 16.5 16.5 17.5 C14.8 18 13.5 15.5 13.2 13.8"/>
  <path d="M12 14.2 C12 18.5 7.5 20 6.5 16.5 C6 14.8 8.5 13.5 10.2 13.2"/>
  <path d="M9.8 12 C5.5 12 4 7.5 7.5 6.5 C9.2 6 10.5 8.5 10.8 10.2"/>
</svg>
)svg";

inline constexpr std::string_view kIconMonitorSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square" stroke-linejoin="miter">
  <polyline points="2 13 6 13 9 5 14 19 17 11 22 11"/>
</svg>
)svg";

inline constexpr std::string_view kIconAudioSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square">
  <line x1="4" y1="9" x2="4" y2="15"/>
  <line x1="8" y1="5" x2="8" y2="19"/>
  <line x1="12" y1="8" x2="12" y2="16"/>
  <line x1="16" y1="4" x2="16" y2="20"/>
  <line x1="20" y1="9" x2="20" y2="15"/>
</svg>
)svg";

inline constexpr std::string_view kIconSystemSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square">
  <rect x="6" y="6" width="12" height="12"/>
  <line x1="9" y1="2" x2="9" y2="6"/>
  <line x1="15" y1="2" x2="15" y2="6"/>
  <line x1="9" y1="18" x2="9" y2="22"/>
  <line x1="15" y1="18" x2="15" y2="22"/>
  <line x1="2" y1="9" x2="6" y2="9"/>
  <line x1="2" y1="15" x2="6" y2="15"/>
  <line x1="18" y1="9" x2="22" y2="9"/>
  <line x1="18" y1="15" x2="22" y2="15"/>
</svg>
)svg";

inline constexpr std::string_view kIconThemeSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square">
  <circle cx="12" cy="12" r="8"/>
  <path d="M12 4 A8 8 0 0 1 12 20 Z" fill="currentColor" stroke="none"/>
</svg>
)svg";

inline constexpr std::string_view kIconChevronSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square">
  <polyline points="4 6 8 10 12 6"/>
</svg>
)svg";

inline constexpr std::string_view kIconAlertSvg = R"svg(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="square">
  <polygon points="12 3 22 20 2 20"/>
  <line x1="12" y1="10" x2="12" y2="14"/>
  <line x1="12" y1="17" x2="12.01" y2="17"/>
</svg>
)svg";

} // namespace nitrosense
