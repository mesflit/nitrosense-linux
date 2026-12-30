#include "views.hpp"

#include <bamboo/bamboo.hpp>
#include <bamboo/components/button/ButtonApi.hpp>
#include <bamboo/components/canvas/CanvasApi.hpp>
#include <bamboo/components/colorpicker/ColorPickerApi.hpp>
#include <bamboo/components/input/InputApi.hpp>
#include <bamboo/components/scroll/ScrollApi.hpp>
#include <bamboo/components/select/SelectApi.hpp>
#include <bamboo/components/slider/SliderApi.hpp>
#include <bamboo/components/switch/SwitchApi.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

using namespace bamboo;

namespace nitrosense {

namespace {

// GLFW key codes (avoid pulling GLFW header directly)
constexpr int kKeyEscape = 256;
constexpr int kKeyEnter  = 257;
constexpr int kKeyTab    = 258;
constexpr int kKeySpace  = 32;
constexpr int kKey1      = 49;
constexpr int kKey5      = 53;
constexpr int kKeyQ      = 81;
constexpr int kKeyR      = 82;
constexpr int kKeyT      = 84;

struct ProfileMeta {
    const char* key;
    const char* label;
    const char* desc;
};

constexpr ProfileMeta kProfiles[] = {
    {"eco", "Eko", "Pil ömrünü uzatmak için düşük güç ve sessiz çalışma"},
    {"quiet", "Sessiz", "Web ve ofis kullanımı için düşük fan sesi"},
    {"balanced", "Dengeli", "Günlük kullanım için performans ve sıcaklık dengesi"},
    {"performance", "Performans", "Oyun ve ağır iş yükü için yüksek güç ve soğutma"},
    {"turbo", "Turbo", "Maksimum CPU/GPU güç ve fan çıkışı"},
};

struct DtsProfileMeta {
    const char* key;
    const char* label;
    const char* desc;
    bool full_width;
};

constexpr DtsProfileMeta kDtsProfiles[] = {
    {"off", "Kapalı (Ham Ses)", "DTS filtresini devre dışı bırakır", false},
    {"music", "Müzik", "Dengeli bas ve temiz tizler (9 biquad)", false},
    {"movie", "Film", "Sinematik alt orta dolgunluk ve diyalog (10 biquad)", false},
    {"voice", "Ses", "Konuşma ve toplantı için vokal odaklı (10 biquad)", false},
    {"strategy", "Oyun: Strateji", "Dengeli sahne ve net uyarı sesleri (7 biquad)", false},
    {"rpg", "Oyun: RPG", "Geniş atmosfer ve orkestral gövde (8 biquad)", false},
    {"shooter", "Oyun: Nişancı", "Ayak sesi ve tiz yön vurgusu (10 biquad)", false},
    {"custom", "Özel", "Temel nötr hoparlör kalibrasyonu (9 biquad)", false},
    {"headphone", "Kulaklık / Harici Çıkış",
     "Dahili hoparlör telafisi olmadan kulaklık, Bluetooth veya harici hoparlör + 10-bant EQ",
     true},
};

std::string fmt_double1(std::optional<double> v, const char* suffix) {
    if (!v) return "--";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%s", *v, suffix);
    return buf;
}

std::string fmt_signed(int v, const char* suffix) {
    char buf[32];
    if (v > 0) std::snprintf(buf, sizeof(buf), "+%d%s", v, suffix);
    else std::snprintf(buf, sizeof(buf), "%d%s", v, suffix);
    return buf;
}

std::string to_upper_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return s;
}

Element lbl(const std::string& value, float size, Color color,
            FontWeight weight = FontWeight::Regular, bool wrap = false) {
    Element e = text(value)
                    .text_size(size)
                    .text_color(color)
                    .font_weight(weight)
                    .text_selectable(false);
    if (wrap) {
        e.text_wrap(TextWrap::Wrap);
    }
    return e;
}

Element mono_lbl(const std::string& value, float size, Color color,
                 FontWeight weight = FontWeight::SemiBold) {
    return text(value)
        .text_size(size)
        .text_color(color)
        .font_weight(weight)
        .font_family("Lilex")
        .text_selectable(false);
}

Element panel(const NitroPalette& p, float pad = 16.0f, float gap_px = 12.0f) {
    return div()
        .flex_col()
        .p(pad)
        .gap(gap_px)
        .bg(p.surface)
        .border(1.0f, p.border_subtle)
        .rounded(10.0f);
}

Element action_button(const std::string& label, const NitroPalette& p, bool primary,
                      bool disabled, std::function<void()> on_click_fn,
                      float min_h_px = 38.0f) {
    button::ButtonProps bp;
    bp.value = label;
    bp.size = 13.0f;
    bp.weight = "semibold";
    bp.fit_content = true;
    bp.height = min_h_px;
    bp.padding_x = 16.0f;
    bp.radius = 6.0f;
    bp.border = true;
    bp.border_width = 1.0f;
    bp.background = primary ? p.hex_accent : p.hex_surface_alt;
    bp.text_color = primary ? p.hex_accent_fg : p.hex_fg;
    bp.border_color = primary ? p.hex_accent : p.hex_border;
    bp.hover = !disabled;
    bp.hover_background = primary ? p.hex_accent_hover : p.hex_surface;
    bp.hover_border_color = primary ? p.hex_accent_hover : p.hex_accent_line;
    bp.hover_text_color = primary ? p.hex_accent_fg : p.hex_fg;

    Element btn = button::build(bp);
    btn.transition("background 140ms ease, border-color 140ms ease");
    if (disabled) {
        btn.opacity(0.45f).cursor(Cursor::Arrow);
    } else {
        btn.cursor(Cursor::Hand).on_click(std::move(on_click_fn));
    }
    return btn;
}

Element stepper_control(const std::string& value_text, const NitroPalette& p,
                        bool disabled, std::function<void()> on_dec,
                        std::function<void()> on_inc, float val_w = 78.0f) {
    auto step_btn = [&](const std::string& sym, std::function<void()> fn) {
        Element b = div()
                        .flex()
                        .items_center()
                        .justify_center()
                        .w(px(30.0f))
                        .h(px(32.0f))
                        .bg(p.surface_alt)
                        .border(1.0f, p.border)
                        .rounded(6.0f)
                        .transition("background 120ms ease, border-color 120ms ease")
                        .child(mono_lbl(sym, 14.0f, p.fg, FontWeight::Bold));
        if (disabled) {
            b.opacity(0.45f).cursor(Cursor::Arrow);
        } else {
            Style hv = b.style();
            hv.bg = p.surface_hover;
            hv.border_color = p.accent_line;
            b.hover_style(hv).cursor(Cursor::Hand).on_click(std::move(fn));
        }
        return b;
    };

    Element box = row().items_center().gap(6.0f);
    box.child(step_btn("-", std::move(on_dec)));
    box.child(div()
                  .flex()
                  .items_center()
                  .justify_center()
                  .w(px(val_w))
                  .h(px(32.0f))
                  .bg(p.bg)
                  .border(1.0f, p.border_subtle)
                  .rounded(6.0f)
                  .child(mono_lbl(value_text, 12.5f, disabled ? p.fg_muted : p.fg,
                                  FontWeight::SemiBold)));
    box.child(step_btn("+", std::move(on_inc)));
    return box;
}

Element switch_row(Ui& ui, const std::string& title, const std::string& subtitle,
                   bool checked, bool disabled, const NitroPalette& p,
                   std::function<void(bool)> on_change) {
    Element r = row()
                    .full_width()
                    .items_center()
                    .justify_between()
                    .gap(12.0f)
                    .py(6.0f);

    Element left = col().grow(1.0f).basis(px(0.0f)).gap(2.0f);
    left.child(lbl(title, 13.5f, disabled ? p.fg_muted : p.fg, FontWeight::SemiBold, true));
    if (!subtitle.empty()) {
        left.child(lbl(subtitle, 12.0f, p.fg_muted, FontWeight::Regular, true));
    }

    toggle::SwitchProps sp;
    sp.checked = checked;
    sp.disabled = disabled;
    sp.width = 44.0f;
    sp.height = 24.0f;
    sp.track_color = p.hex_surface_alt;
    sp.track_on_color = p.hex_accent;
    sp.border_width = 1.0f;
    sp.border_color = checked ? p.hex_accent : p.hex_border;
    sp.thumb_color = p.hex_fg;
    sp.thumb_on_color = p.hex_accent_fg;
    if (!disabled) {
        sp.on_change = std::move(on_change);
    }

    Element sw = toggle::build(sp, ui);
    sw.cursor(disabled ? Cursor::Arrow : Cursor::Hand);

    r.child(left);
    r.child(sw);
    return r;
}

Element build_select(Ui& ui, const std::string& name, const std::string& current_value,
                     const std::vector<std::pair<std::string, std::string>>& options,
                     float width_px, bool disabled, const NitroPalette& p,
                     std::function<void(std::string)> on_change) {
    std::string display_val = current_value;
    for (const auto& [val, label] : options) {
        if (val == current_value) {
            display_val = label;
            break;
        }
    }

    if (disabled) {
        return div()
            .flex()
            .items_center()
            .justify_between()
            .w(px(width_px))
            .h(px(36.0f))
            .px(12.0f)
            .bg(p.surface_alt)
            .border(1.0f, p.border_subtle)
            .rounded(6.0f)
            .opacity(0.5f)
            .child(lbl(display_val, 13.0f, p.fg_muted, FontWeight::Medium).ellipsis());
    }

    select::SelectProps sp;
    sp.name = name;
    sp.value = display_val;
    sp.placeholder = "Seçin";
    sp.width = width_px;
    sp.height = 36.0f;
    sp.radius = 6.0f;
    sp.border_width = 1.0f;
    sp.border_color = p.hex_border;
    sp.background = p.hex_surface_alt;
    sp.text_color = p.hex_fg;
    sp.placeholder_color = p.hex_fg_muted;
    sp.text_size = 13.0f;
    sp.weight = "medium";
    sp.chevron = std::string(kIconChevronSvg);
    sp.chevron_size = 13.0f;
    sp.chevron_color = p.hex_fg_muted;
    sp.selected_background = p.hex_accent_soft;

    sp.menu.min_width = width_px;
    sp.menu.background = p.hex_surface;
    sp.menu.border_color = p.hex_border;
    sp.menu.radius = 8.0f;
    sp.menu.item_height = 34.0f;
    sp.menu.item_text_size = 13.0f;
    sp.menu.item_text_color = p.hex_fg;
    sp.menu.item_hover_background = p.hex_surface_alt;

    for (const auto& [val, label] : options) {
        menu::MenuItem item;
        item.label = label;
        item.value = val;
        sp.menu.items.push_back(std::move(item));
    }
    sp.on_change = std::move(on_change);

    Element el = select::build(ui, sp);
    el.cursor(Cursor::Hand);
    return el;
}

// ── Sidebar Navigation Shell ────────────────────────────────────────────────

Element build_sidebar(Ui& ui, AppState& app, const NitroPalette& p) {
    Element sb = col()
                     .w(px(224.0f))
                     .shrink(0.0f)
                     .h(pct(100.0f))
                     .bg(p.sidebar)
                     .border(1.0f, p.border_subtle)
                     .p(14.0f)
                     .gap(8.0f);

    // Brand header with real NitroSense SVG mark
    Element brand_row = row().items_center().gap(10.0f).pb(4.0f);
    brand_row.child(div()
                        .size(px(34.0f), px(34.0f))
                        .shrink(0.0f)
                        .icon_svg(std::string(kNitroBrandSvg)));
    Element brand_txt = col().gap(1.0f);
    brand_txt.child(lbl("NITROSENSE", 15.5f, p.accent_line, FontWeight::ExtraBold)
                        .letter_spacing(0.8f));
    brand_txt.child(lbl("Linux Kontrol Merkezi", 11.0f, p.fg_muted, FontWeight::Medium));
    brand_row.child(brand_txt);
    sb.child(brand_row);

    // Hardware identity summary
    std::string model_line = app.hw.dmi.product.empty() ? "Donanım okunuyor..." : app.hw.dmi.product;
    std::string bios_line = app.hw.dmi.bios.empty() ? "" : ("BIOS " + app.hw.dmi.bios);
    Element hw_box = col()
                         .full_width()
                         .px(10.0f)
                         .py(8.0f)
                         .bg(p.surface)
                         .border(1.0f, p.border_subtle)
                         .rounded(6.0f)
                         .gap(2.0f);
    hw_box.child(lbl(model_line, 12.0f, p.fg, FontWeight::SemiBold).ellipsis());
    if (!bios_line.empty()) {
        hw_box.child(mono_lbl(bios_line, 11.0f, p.fg_muted, FontWeight::Regular).ellipsis());
    }
    sb.child(hw_box);

    // Section label
    sb.child(lbl("KONTROL MODÜLLERİ", 10.5f, p.fg_muted, FontWeight::Bold)
                 .pt(8.0f)
                 .pl(6.0f)
                 .letter_spacing(0.5f));

    struct NavItem {
        NavTab tab;
        const char* label;
        const char* shortcut;
        std::string_view icon;
    };
    const NavItem nav_items[] = {
        {NavTab::Home, "Ana Sayfa", "1", kIconCockpitSvg},
        {NavTab::Fan, "Fan Kontrolü", "2", kIconFanSvg},
        {NavTab::Monitor, "İzleme ve GPU", "3", kIconMonitorSvg},
        {NavTab::Audio, "Ses (DTS:X)", "4", kIconAudioSvg},
        {NavTab::System, "Sistem ve Pil", "5", kIconSystemSvg},
    };

    for (int i = 0; i < 5; ++i) {
        const auto& item = nav_items[i];
        const bool active = (app.active_tab == item.tab);
        const bool focused = (app.focused_nav_index == i);

        Element btn = row()
                          .full_width()
                          .h(px(44.0f))
                          .items_center()
                          .gap(10.0f)
                          .pr(10.0f)
                          .rounded(7.0f)
                          .bg(active ? p.accent_soft : colors::transparent)
                          .border(focused ? 2.0f : 1.0f,
                                  focused ? p.focus : (active ? p.accent_line : colors::transparent))
                          .transition("background 140ms ease, border-color 140ms ease")
                          .cursor(Cursor::Hand);

        if (!active) {
            Style hv = btn.style();
            hv.bg = p.surface_alt;
            hv.border_color = p.border_subtle;
            btn.hover_style(hv);
        }

        // 3px precision crimson identity indicator bar on active destination
        btn.child(div()
                      .w(px(3.0f))
                      .h(px(22.0f))
                      .rounded(2.0f)
                      .bg(active ? p.accent_line : colors::transparent));

        btn.child(div()
                      .size(px(18.0f), px(18.0f))
                      .shrink(0.0f)
                      .icon_svg(std::string(item.icon))
                      .icon_tint(active ? p.accent_line : p.fg_muted));

        btn.child(lbl(item.label, 13.5f, active ? p.fg : p.fg_muted,
                      active ? FontWeight::Bold : FontWeight::Medium)
                      .grow(1.0f));

        btn.child(mono_lbl(item.shortcut, 10.5f, p.fg_muted, FontWeight::Regular));

        btn.on_click([&ui, &app, t = item.tab, i] {
            app.focused_nav_index = i;
            app.set_tab(t);
            ui.request_repaint();
        });

        sb.child(btn);
    }

    sb.child(spacer());

    // Live driver + daemon status readout (real state, text + indicator)
    const bool drv_ok = app.hw.valid;
    Element drv_box = col()
                          .full_width()
                          .px(10.0f)
                          .py(8.0f)
                          .bg(p.surface)
                          .border(1.0f, p.border_subtle)
                          .rounded(6.0f)
                          .gap(3.0f);

    Element drv_head = row().items_center().gap(6.0f);
    drv_head.child(div()
                       .size(px(8.0f), px(8.0f))
                       .rounded_full()
                       .bg(drv_ok ? p.ok : p.err));
    drv_head.child(lbl(drv_ok ? ("Sürücü: " + app.hw.backend) : "Sürücü Bulunamadı",
                       11.5f, p.fg, FontWeight::SemiBold)
                       .ellipsis());
    drv_box.child(drv_head);
    drv_box.child(lbl(app.hw.daemon.connected ? "nitrosensed: Bağlı" : "Doğrudan sysfs modu",
                      11.0f, p.fg_muted, FontWeight::Regular));
    sb.child(drv_box);

    // Working Dark / Light theme toggle button
    Element theme_btn = row()
                            .full_width()
                            .h(px(40.0f))
                            .items_center()
                            .justify_center()
                            .gap(8.0f)
                            .bg(p.surface_alt)
                            .border(1.0f, p.border)
                            .rounded(7.0f)
                            .transition("background 140ms ease, border-color 140ms ease")
                            .cursor(Cursor::Hand)
                            .child(div()
                                       .size(px(16.0f), px(16.0f))
                                       .icon_svg(std::string(kIconThemeSvg))
                                       .icon_tint(p.fg))
                            .child(lbl(app.dark_theme ? "Açık Tema (Ctrl+T)" : "Koyu Tema (Ctrl+T)",
                                       12.5f, p.fg, FontWeight::SemiBold));
    {
        Style hv = theme_btn.style();
        hv.bg = p.surface_hover;
        hv.border_color = p.accent_line;
        theme_btn.hover_style(hv);
    }
    theme_btn.on_click([&ui, &app] { app.toggle_theme(ui); });
    sb.child(theme_btn);

    return sb;
}

// ── Top Feedback / Loading / Error Banner (R-27) ────────────────────────────

Element build_banner(Ui& ui, AppState& app, const NitroPalette& p) {
    Element bar = row()
                      .full_width()
                      .items_center()
                      .gap(10.0f)
                      .px(14.0f)
                      .py(10.0f)
                      .bg(app.banner.is_error ? p.err_soft : p.surface_alt)
                      .border(1.0f, app.banner.is_error ? p.accent_line : p.border)
                      .rounded(8.0f);

    if (app.banner.is_error) {
        bar.child(div()
                      .size(px(18.0f), px(18.0f))
                      .shrink(0.0f)
                      .icon_svg(std::string(kIconAlertSvg))
                      .icon_tint(p.err));
    }

    bar.child(lbl(app.banner.text, 13.0f, p.fg, FontWeight::Medium, true)
                  .grow(1.0f)
                  .basis(px(0.0f)));

    bar.child(action_button("Kapat", p, false, false, [&ui, &app] {
        app.dismiss_banner();
        ui.request_repaint();
    }, 30.0f));
    return bar;
}

// ── Page 1: Ana Sayfa (Cockpit) ─────────────────────────────────────────────

Element build_home_page(Ui&, AppState& app, const NitroPalette& p) {
    Element page = col().full_width().gap(16.0f);

    // Power & AC Status Header Strip
    Element pwr_card = panel(p, 16.0f, 6.0f);
    Element top_row = row().full_width().items_center().justify_between().gap(12.0f);

    std::string ac_txt = "Güç durumu okunuyor...";
    std::string ac_hint = "Donanım sensörlerinden veri bekleniyor.";
    if (app.hw.valid) {
        const bool ac = app.hw.power.ac_online.value_or(true);
        ac_txt = ac ? "Adaptör Bağlı" : "Pil Gücünde";
        if (app.hw.power.battery_pct) {
            ac_txt += "  |  Pil: %" + std::to_string(*app.hw.power.battery_pct);
            if (!app.hw.power.battery_status.empty()) {
                ac_txt += " (" + app.hw.power.battery_status + ")";
            }
        }
        if (app.hw.power.battery_boost.has_value()) {
            ac_txt += std::string("  |  Battery Boost: ") +
                      (*app.hw.power.battery_boost ? "Açık" : "Kapalı");
        }
        ac_hint = ac
                      ? "AC adaptörü bağlı: tüm desteklenen donanım profilleri kullanılabilir."
                      : "Pil gücünde yalnızca Eko ve Dengeli profilleri kullanılabilir.";
    }

    top_row.child(lbl(ac_txt, 15.5f, p.fg, FontWeight::Bold, true).grow(1.0f).basis(px(0.0f)));
    top_row.child(action_button("Yenile (Ctrl+R)", p, false, false,
                                [&app] { app.trigger_refresh(); }, 34.0f));
    pwr_card.child(top_row);
    pwr_card.child(lbl(ac_hint, 12.5f, p.fg_muted, FontWeight::Regular, true));
    page.child(pwr_card);

    // Asymmetric 2-column Cockpit Body (Left 5/12: Operating Mode, Right 7/12: Gauges + dGPU)
    Element body = row().full_width().gap(16.0f).items_start();

    // Left column: Focal point - System Operating Mode
    Element mode_card = panel(p, 16.0f, 10.0f).grow(5.0f).basis(px(0.0f));
    mode_card.child(lbl("Sistem Kullanım Modu", 16.0f, p.fg, FontWeight::Bold));
    mode_card.child(lbl("Donanımın desteklediği WMI profilleri", 12.5f, p.fg_muted));

    const bool on_battery = app.hw.valid && app.hw.power.ac_online.has_value() && !(*app.hw.power.ac_online);
    const auto& sup = app.hw.supported_profiles;

    for (const auto& pm : kProfiles) {
        const bool is_supported =
            sup.empty() || std::find(sup.begin(), sup.end(), pm.key) != sup.end();
        if (!is_supported) continue;

        const bool active = (app.hw.current_profile == pm.key);
        const bool blocked_bat =
            on_battery && (std::string_view(pm.key) == "quiet" ||
                           std::string_view(pm.key) == "performance" ||
                           std::string_view(pm.key) == "turbo");
        const bool disabled = !app.hw.valid || blocked_bat;

        Element mcard = col()
                            .full_width()
                            .min_h(px(58.0f))
                            .px(14.0f)
                            .py(11.0f)
                            .gap(3.0f)
                            .rounded(8.0f)
                            .bg(active ? p.accent : p.surface_alt)
                            .border(1.0f, active ? p.accent : p.border)
                            .transition("background 140ms ease, border-color 140ms ease");

        Element head = row().full_width().items_center().justify_between();
        head.child(lbl(pm.label, 14.0f, active ? p.accent_fg : p.fg, FontWeight::Bold));
        if (active) {
            head.child(mono_lbl("AKTİF", 10.5f, p.accent_fg, FontWeight::Bold));
        } else if (blocked_bat) {
            head.child(mono_lbl("AC GEREKLİ", 10.0f, p.fg_muted, FontWeight::SemiBold));
        }
        mcard.child(head);
        mcard.child(lbl(pm.desc, 12.0f, active ? p.accent_fg : p.fg_muted, FontWeight::Regular, true));

        if (disabled) {
            mcard.opacity(0.45f).cursor(Cursor::Arrow);
        } else {
            if (!active) {
                Style hv = mcard.style();
                hv.bg = p.surface_hover;
                hv.border_color = p.accent_line;
                mcard.hover_style(hv);
            }
            mcard.cursor(Cursor::Hand).on_click([&app, key = std::string(pm.key)] {
                app.select_profile(key);
            });
        }
        mode_card.child(mcard);
    }
    body.child(mode_card);

    // Right column: Radial GPU-accelerated Canvas2D Telemetry Gauges + dGPU summary
    Element right_col = col().grow(7.0f).basis(px(0.0f)).gap(16.0f);

    Element gauge_card = panel(p, 16.0f, 12.0f);
    gauge_card.child(lbl("Anlık Sıcaklık ve Fan", 16.0f, p.fg, FontWeight::Bold));

    auto make_gauge = [](std::shared_ptr<canvas::Canvas2D> c) {
        canvas::CanvasProps cp;
        cp.width = 144.0f;
        cp.height = 134.0f;
        cp.radius = 6.0f;
        cp.canvas = std::move(c);
        return canvas::build(cp);
    };

    Element g_grid = div().grid().grid_auto_fill(144.0f).gap(10.0f).full_width();
    g_grid.child(make_gauge(app.gauge_cpu_temp));
    g_grid.child(make_gauge(app.gauge_gpu_temp));
    g_grid.child(make_gauge(app.gauge_sys_temp));
    g_grid.child(make_gauge(app.gauge_cpu_fan));
    g_grid.child(make_gauge(app.gauge_gpu_fan));
    gauge_card.child(g_grid);
    right_col.child(gauge_card);

    // dGPU Telemetry Summary Card
    Element gpu_card = panel(p, 16.0f, 8.0f);
    gpu_card.child(lbl("Ayrık Grafik Birimi (dGPU)", 15.5f, p.fg, FontWeight::Bold));
    if (!app.hw.gpu.name.empty()) {
        gpu_card.child(lbl(app.hw.gpu.name, 13.5f, p.fg, FontWeight::SemiBold, true));
        Element metrics = row().full_width().wrap().gap(16.0f).pt(4.0f);
        auto metric_item = [&](const std::string& k, const std::string& v, Color vc) {
            return col()
                .gap(2.0f)
                .child(lbl(k, 11.0f, p.fg_muted, FontWeight::Medium))
                .child(mono_lbl(v, 14.0f, vc, FontWeight::Bold));
        };
        if (app.hw.gpu.temp_c) {
            metrics.child(metric_item("Sıcaklık", std::to_string(*app.hw.gpu.temp_c) + "°C", p.chart_gpu));
        }
        if (app.hw.gpu.util_pct) {
            metrics.child(metric_item("Kullanım", "%" + std::to_string(*app.hw.gpu.util_pct), p.fg));
        }
        if (app.hw.gpu.graphics_mhz) {
            metrics.child(metric_item("Çekirdek", std::to_string(*app.hw.gpu.graphics_mhz) + " MHz", p.fg));
        }
        if (app.hw.gpu.memory_mhz) {
            metrics.child(metric_item("Bellek", std::to_string(*app.hw.gpu.memory_mhz) + " MHz", p.fg));
        }
        if (app.hw.gpu.power_w) {
            metrics.child(metric_item("Güç", fmt_double1(app.hw.gpu.power_w, " W"), p.ok));
        }
        gpu_card.child(metrics);
    } else {
        gpu_card.child(lbl("Ayrık NVIDIA GPU uyku modunda veya algılanmadı.", 13.0f,
                           p.fg_muted, FontWeight::Regular, true));
    }
    right_col.child(gpu_card);

    body.child(right_col);
    page.child(body);
    return page;
}

// ── Page 2: Fan Kontrolü ────────────────────────────────────────────────────

Element build_fan_page(Ui& ui, AppState& app, const NitroPalette& p) {
    Element page = col().full_width().gap(16.0f);

    // Mode Selector Card
    Element mode_card = panel(p, 16.0f, 10.0f);
    Element head = row().full_width().items_center().justify_between().gap(12.0f);
    head.child(lbl("Fan Kontrolü", 16.0f, p.fg, FontWeight::Bold));
    std::string fstatus = "Mevcut mod: " + to_upper_ascii(app.hw.fan.mode);
    if (app.hw.fan.cpu_pct && app.hw.fan.gpu_pct) {
        fstatus += " (Hedef CPU: %" + std::to_string(*app.hw.fan.cpu_pct) +
                   ", GPU: %" + std::to_string(*app.hw.fan.gpu_pct) + ")";
    }
    head.child(mono_lbl(fstatus, 12.0f, p.fg_muted, FontWeight::Medium));
    mode_card.child(head);

    Element seg = row().full_width().gap(10.0f);
    struct FanModeBtn { const char* key; const char* title; const char* sub; };
    const FanModeBtn fmodes[] = {
        {"auto", "Oto", "EC termal tablosu yönetir"},
        {"max", "Maks", "Tüm fanlar %100 maksimum devir"},
        {"custom", "Özel", "Aşağıdaki CPU/GPU yüzdelerini uygula"},
    };
    for (const auto& fm : fmodes) {
        const bool active = (app.hw.fan.mode == fm.key);
        Element b = col()
                        .grow(1.0f)
                        .basis(px(0.0f))
                        .px(14.0f)
                        .py(10.0f)
                        .gap(2.0f)
                        .rounded(8.0f)
                        .bg(active ? p.accent : p.surface_alt)
                        .border(1.0f, active ? p.accent : p.border)
                        .transition("background 140ms ease, border-color 140ms ease")
                        .cursor(Cursor::Hand)
                        .child(lbl(fm.title, 14.0f, active ? p.accent_fg : p.fg, FontWeight::Bold))
                        .child(lbl(fm.sub, 11.5f, active ? p.accent_fg : p.fg_muted, FontWeight::Regular, true));
        if (!active) {
            Style hv = b.style();
            hv.bg = p.surface_hover;
            hv.border_color = p.accent_line;
            b.hover_style(hv);
        }
        b.on_click([&app, key = std::string(fm.key)] { app.set_fan_mode(key); });
        seg.child(b);
    }
    mode_card.child(seg);
    page.child(mode_card);

    // Custom Fixed Speed Sliders Card
    Element custom_card = panel(p, 16.0f, 12.0f);
    custom_card.child(lbl("Sabit Özel Fan Hızı (%0 - %100)", 15.5f, p.fg, FontWeight::Bold));
    custom_card.child(lbl("0 değeri ilgili fanı otomatik kontrole bırakır. İnce ayar için sürgüyü veya ok tuşlarını kullanabilirsiniz.",
                          12.5f, p.fg_muted, FontWeight::Regular, true));

    auto fan_slider_row = [&](const std::string& label, const std::string& skey,
                              int& target_val, std::optional<int> live_rpm) {
        Element r = row().full_width().items_center().gap(14.0f);
        r.child(lbl(label, 13.5f, p.fg, FontWeight::SemiBold).w(px(96.0f)).shrink(0.0f));

        slider::SliderProps sp;
        sp.value = static_cast<float>(target_val);
        sp.min = 0.0f;
        sp.max = 100.0f;
        sp.step = 1.0f;
        sp.width = 360.0f;
        sp.height = 28.0f;
        sp.track_height = 6.0f;
        sp.thumb_size = 18.0f;
        sp.state_key = skey;
        sp.style.track_background = p.hex_surface_alt;
        sp.style.track_border_color = p.hex_border;
        sp.style.fill_background = p.hex_accent;
        sp.style.thumb_background = p.hex_fg;
        sp.style.thumb_border_color = p.hex_accent;
        sp.on_change = [&ui, &app, &target_val](float v) {
            target_val = std::clamp(static_cast<int>(std::lround(v)), 0, 100);
            app.custom_fan_dirty = true;
            ui.request_repaint();
        };
        r.child(slider::build(sp, ui).cursor(Cursor::Hand));

        r.child(mono_lbl("%" + std::to_string(target_val), 13.5f, p.fg, FontWeight::Bold)
                    .w(px(48.0f)));
        std::string rpm_txt = live_rpm ? (std::to_string(*live_rpm) + " RPM") : "-- RPM";
        r.child(mono_lbl(rpm_txt, 12.5f, p.fg_muted, FontWeight::Medium).w(px(92.0f)));
        return r;
    };

    custom_card.child(fan_slider_row("CPU Fan", "fan_custom_cpu", app.custom_cpu_fan,
                                     app.hw.sensors.cpu_fan_rpm));
    custom_card.child(fan_slider_row("GPU Fan", "fan_custom_gpu", app.custom_gpu_fan,
                                     app.hw.sensors.gpu_fan_rpm));

    Element apply_row = row().full_width().justify_end();
    apply_row.child(action_button("Özel Hızları Uygula", p, true, !app.hw.valid,
                                  [&app] { app.apply_custom_fan(); }));
    custom_card.child(apply_row);
    page.child(custom_card);

    // Graphical Temperature-vs-Fan Curve Card
    Element curve_card = panel(p, 16.0f, 12.0f);
    curve_card.child(switch_row(
        ui, "Sıcaklığa Göre Fan Eğrisi (nitrosensed)",
        "Etkinleştirildiğinde daemon her 2 saniyede sıcaklığı okuyup aşağıdaki eğriye göre fanları yönetir.",
        app.draft_curve.enabled, !app.hw.daemon.connected, p,
        [&app](bool next) { app.toggle_fan_curve(next); }));

    canvas::CanvasProps fcp;
    fcp.width = 824.0f;
    fcp.height = 198.0f;
    fcp.radius = 6.0f;
    fcp.canvas = app.canvas_fan_curve;
    curve_card.child(canvas::build(fcp));

    // 6-point editor table (CPU & GPU)
    Element pt_grid = col().full_width().gap(8.0f);
    Element hdr_row = row().full_width().items_center().gap(8.0f);
    hdr_row.child(lbl("Eğri Noktası", 12.0f, p.fg_muted, FontWeight::Bold).w(px(86.0f)));
    hdr_row.child(lbl("CPU Sıcaklık", 12.0f, p.chart_cpu, FontWeight::Bold).grow(1.0f));
    hdr_row.child(lbl("CPU Fan %", 12.0f, p.chart_cpu, FontWeight::Bold).grow(1.0f));
    hdr_row.child(lbl("GPU Sıcaklık", 12.0f, p.chart_gpu, FontWeight::Bold).grow(1.0f));
    hdr_row.child(lbl("GPU Fan %", 12.0f, p.chart_gpu, FontWeight::Bold).grow(1.0f));
    pt_grid.child(hdr_row);

    for (std::size_t idx = 0; idx < 6; ++idx) {
        Element r = row().full_width().items_center().gap(8.0f);
        r.child(mono_lbl("Nokta #" + std::to_string(idx + 1), 12.0f, p.fg_muted, FontWeight::SemiBold)
                    .w(px(86.0f)));

        auto& cp = app.draft_curve.cpu_points[idx];
        auto& gp = app.draft_curve.gpu_points[idx];

        auto mk_step = [&](int& field, int lo, int hi, int delta, const char* suf) {
            return stepper_control(
                       std::to_string(field) + suf, p, false,
                       [&ui, &app, &field, lo, delta] {
                           field = std::max(lo, field - delta);
                           app.fan_curve_dirty = true;
                           app.redraw_canvases();
                           ui.request_repaint();
                       },
                       [&ui, &app, &field, hi, delta] {
                           field = std::min(hi, field + delta);
                           app.fan_curve_dirty = true;
                           app.redraw_canvases();
                           ui.request_repaint();
                       },
                       54.0f)
                .grow(1.0f);
        };

        r.child(mk_step(cp.temp_c, 30, 100, 2, "°C"));
        r.child(mk_step(cp.speed_pct, 20, 100, 5, "%"));
        r.child(mk_step(gp.temp_c, 30, 100, 2, "°C"));
        r.child(mk_step(gp.speed_pct, 20, 100, 5, "%"));
        pt_grid.child(r);
    }
    curve_card.child(pt_grid);

    Element foot = row().full_width().items_center().justify_between().gap(12.0f).pt(6.0f);
    Element hyst_row = row().items_center().gap(10.0f);
    hyst_row.child(lbl("Histerezis (°C):", 13.0f, p.fg, FontWeight::SemiBold));
    hyst_row.child(stepper_control(
        std::to_string(app.draft_curve.hysteresis_c) + "°C", p, false,
        [&ui, &app] {
            app.draft_curve.hysteresis_c = std::max(1, app.draft_curve.hysteresis_c - 1);
            app.fan_curve_dirty = true;
            ui.request_repaint();
        },
        [&ui, &app] {
            app.draft_curve.hysteresis_c = std::min(15, app.draft_curve.hysteresis_c + 1);
            app.fan_curve_dirty = true;
            ui.request_repaint();
        },
        56.0f));
    foot.child(hyst_row);
    foot.child(action_button("Eğriyi Kaydet ve Uygula", p, true, !app.hw.daemon.connected,
                             [&app] { app.save_fan_curve(); }));
    curve_card.child(foot);
    page.child(curve_card);

    return page;
}

// ── Page 3: İzleme ve GPU ───────────────────────────────────────────────────

Element build_monitor_page(Ui& ui, AppState& app, const NitroPalette& p) {
    Element page = col().full_width().gap(14.0f);

    // Header + explicit Pause/Resume control (R-39)
    Element top_bar = row().full_width().items_center().justify_between().gap(12.0f);
    top_bar.child(lbl("Canlı Donanım İzleme (Son 60 Örnek)", 16.5f, p.fg, FontWeight::Bold));
    top_bar.child(action_button(app.monitoring_paused ? "Grafiğe Devam Et" : "Grafiği Duraklat",
                                p, false, false, [&ui, &app] {
                                    app.toggle_monitoring_pause();
                                    ui.request_repaint();
                                }, 34.0f));
    page.child(top_bar);

    // Temperature chart
    Element t_card = panel(p, 14.0f, 8.0f);
    canvas::CanvasProps tcp;
    tcp.width = 824.0f;
    tcp.height = 186.0f;
    tcp.radius = 6.0f;
    tcp.canvas = app.chart_temps;
    t_card.child(canvas::build(tcp));
    page.child(t_card);

    // Fan RPM chart
    Element f_card = panel(p, 14.0f, 8.0f);
    canvas::CanvasProps fcp;
    fcp.width = 824.0f;
    fcp.height = 186.0f;
    fcp.radius = 6.0f;
    fcp.canvas = app.chart_fans;
    f_card.child(canvas::build(fcp));
    page.child(f_card);

    // NVIDIA NVML GPU Power Limit & Clock Control Card
    Element oc_card = panel(p, 16.0f, 12.0f);
    Element oc_head = row().full_width().items_center().justify_between().gap(10.0f).wrap();
    oc_head.child(lbl("NVIDIA GPU Kontrolü (NVML Güç Limiti ve Saat Offseti)",
                      15.5f, p.fg, FontWeight::Bold));
    Element oc_btns = row().items_center().gap(8.0f);
    const bool has_gpu = !app.hw.gpu.name.empty();
    oc_btns.child(action_button("Nitro INI OC", p, false, !has_gpu,
                                [&app] { app.apply_gpu_ini_oc(); }, 34.0f));
    oc_btns.child(action_button("Varsayılana Sıfırla", p, false, !has_gpu,
                                [&app] { app.reset_gpu_oc(); }, 34.0f));
    oc_head.child(oc_btns);
    oc_card.child(oc_head);

    std::string oc_summary = "NVIDIA GPU aktif değil veya uyku modunda.";
    if (has_gpu) {
        std::ostringstream os;
        os << "PCI: " << (app.hw.gpu.pci_id.empty() ? "--" : app.hw.gpu.pci_id)
           << "  |  Güç Limiti: " << fmt_double1(app.hw.gpu.power_limit_w, " W");
        if (app.hw.gpu.power_limit_writable) {
            os << " (Aralık " << fmt_double1(app.hw.gpu.power_min_w, "")
               << "-" << fmt_double1(app.hw.gpu.power_max_w, " W") << ")";
        } else {
            os << " (EC / Dynamic Boost yönetiyor, manuel yazma VBIOS kilitli)";
        }
        os << "  |  Offset: Çekirdek "
           << (app.hw.gpu.core_offset_mhz ? fmt_signed(*app.hw.gpu.core_offset_mhz, " MHz") : "--")
           << ", Bellek "
           << (app.hw.gpu.mem_offset_mhz ? fmt_signed(*app.hw.gpu.mem_offset_mhz, " MHz") : "--");
        if (app.cfg.performance_ini_oc) {
            os << "  |  INI: " << fmt_signed(app.cfg.performance_ini_oc->core_mhz, "")
               << " / " << fmt_signed(app.cfg.performance_ini_oc->mem_mhz, " MHz");
        }
        oc_summary = os.str();
    }
    oc_card.child(lbl(oc_summary, 12.5f, p.fg_muted, FontWeight::Regular, true));

    oc_card.child(switch_row(
        ui, "Profil değişiminde Nitro ANV15-41.ini OC tablosunu otomatik uygula",
        "Performans / Turbo profiline geçildiğinde kayıtlı GPU çekirdek ve bellek offsetlerini uygular.",
        app.draft_gpu_sync, !app.hw.daemon.connected, p,
        [&app](bool next) { app.toggle_gpu_oc_sync(next); }));

    // Power Limit Slider
    const int pmin = app.hw.gpu.power_min_w ? std::max(5, static_cast<int>(std::lround(*app.hw.gpu.power_min_w))) : 25;
    const int pmax = app.hw.gpu.power_max_w ? std::max(pmin + 5, static_cast<int>(std::lround(*app.hw.gpu.power_max_w))) : 75;
    Element pwr_row = row().full_width().items_center().gap(14.0f);
    pwr_row.child(lbl("GPU Güç Limiti (W)", 13.0f,
                      app.hw.gpu.power_limit_writable ? p.fg : p.fg_muted, FontWeight::SemiBold)
                      .w(px(140.0f)));
    slider::SliderProps psp;
    psp.value = static_cast<float>(std::clamp(app.draft_gpu_power_w, pmin, pmax));
    psp.min = static_cast<float>(pmin);
    psp.max = static_cast<float>(pmax);
    psp.step = 1.0f;
    psp.width = 300.0f;
    psp.height = 28.0f;
    psp.disabled = !app.hw.gpu.power_limit_writable;
    psp.state_key = "gpu_power_limit";
    psp.style.track_background = p.hex_surface_alt;
    psp.style.fill_background = p.hex_accent;
    psp.style.thumb_background = p.hex_fg;
    psp.on_change = [&app](float v) {
        app.draft_gpu_power_w = static_cast<int>(std::lround(v));
        app.gpu_dirty = true;
    };
    pwr_row.child(slider::build(psp, ui).cursor(app.hw.gpu.power_limit_writable ? Cursor::Hand : Cursor::Arrow));
    pwr_row.child(mono_lbl(std::to_string(app.draft_gpu_power_w) + " W", 13.0f,
                           app.hw.gpu.power_limit_writable ? p.fg : p.fg_muted, FontWeight::Bold));
    oc_card.child(pwr_row);

    // Core & Memory Offset Steppers + Apply
    Element clk_row = row().full_width().items_center().justify_between().wrap().gap(12.0f);
    Element steppers = row().items_center().wrap().gap(16.0f);

    Element core_grp = row().items_center().gap(8.0f);
    core_grp.child(lbl("Çekirdek:", 13.0f, p.fg, FontWeight::SemiBold));
    core_grp.child(stepper_control(
        fmt_signed(app.draft_gpu_core_mhz, " MHz"), p, !has_gpu,
        [&ui, &app] {
            app.draft_gpu_core_mhz = std::max(-200, app.draft_gpu_core_mhz - 10);
            app.gpu_dirty = true;
            ui.request_repaint();
        },
        [&ui, &app] {
            app.draft_gpu_core_mhz = std::min(250, app.draft_gpu_core_mhz + 10);
            app.gpu_dirty = true;
            ui.request_repaint();
        },
        86.0f));
    steppers.child(core_grp);

    Element mem_grp = row().items_center().gap(8.0f);
    mem_grp.child(lbl("Bellek:", 13.0f, p.fg, FontWeight::SemiBold));
    mem_grp.child(stepper_control(
        fmt_signed(app.draft_gpu_mem_mhz, " MHz"), p, !has_gpu,
        [&ui, &app] {
            app.draft_gpu_mem_mhz = std::max(-500, app.draft_gpu_mem_mhz - 25);
            app.gpu_dirty = true;
            ui.request_repaint();
        },
        [&ui, &app] {
            app.draft_gpu_mem_mhz = std::min(600, app.draft_gpu_mem_mhz + 25);
            app.gpu_dirty = true;
            ui.request_repaint();
        },
        86.0f));
    steppers.child(mem_grp);

    clk_row.child(steppers);
    clk_row.child(action_button("GPU Ayarlarını Uygula", p, true, !has_gpu || !app.hw.daemon.connected,
                                [&app] { app.apply_gpu_custom(); }));
    oc_card.child(clk_row);
    page.child(oc_card);

    return page;
}

// ── Page 4: Ses (DTS:X Ultra) ───────────────────────────────────────────────

Element build_audio_page(Ui& ui, AppState& app, const NitroPalette& p) {
    Element page = col().full_width().gap(16.0f);

    // Status + Bass/Dialog Switches Card
    Element head_card = panel(p, 16.0f, 10.0f);
    head_card.child(lbl("DTS:X Ultra Hoparlör Ses İşleme (Acer 1025:1758)",
                        16.0f, p.fg, FontWeight::Bold));
    std::string st_line = "Aktif Mod: " + to_upper_ascii(app.dts.mode) +
                          "  |  PipeWire Servisi: " +
                          (app.dts.service_running ? "Çalışıyor" : "Durduruldu") +
                          "  |  Hedef: " +
                          (app.dts.target_sink.empty() ? "Otomatik" : app.dts.target_sink);
    head_card.child(mono_lbl(st_line, 12.0f, p.fg_muted, FontWeight::Regular));

    Element opts = row().full_width().gap(24.0f).wrap();
    opts.child(switch_row(ui, "TBHDX Bas Güçlendirme",
                          "Dahili hoparlörler için psikoakustik alt-bas sıcaklığı",
                          app.draft_dts_bass, false, p, [&app](bool next) {
                              app.draft_dts_bass = next;
                              app.update_dts_options();
                          })
                   .grow(1.0f)
                   .basis(px(260.0f)));
    opts.child(switch_row(ui, "Diyalog Netliği",
                          "1.85 kHz vokal bandını konuşma netliği için öne çıkarır",
                          app.draft_dts_dialog, false, p, [&app](bool next) {
                              app.draft_dts_dialog = next;
                              app.update_dts_options();
                          })
                   .grow(1.0f)
                   .basis(px(260.0f)));
    head_card.child(opts);
    page.child(head_card);

    // DTS Profile Selector Card
    Element modes_card = panel(p, 16.0f, 10.0f);
    modes_card.child(lbl("Ses Profilleri (PipeWire filter-chain)", 15.5f, p.fg, FontWeight::Bold));
    modes_card.child(lbl("XPERI DTS APO4x (1.14.18.0) paketinden çıkarılan 44.1/48 kHz Realtek ALC245 biquad kalibrasyon profilleri.",
                         12.5f, p.fg_muted, FontWeight::Regular, true));

    Element grid_box = div().grid().grid_cols(2).gap(10.0f).full_width();
    for (const auto& dm : kDtsProfiles) {
        const bool active = (app.dts.mode == dm.key);
        Element btn = col()
                          .full_width()
                          .min_h(px(58.0f))
                          .px(14.0f)
                          .py(10.0f)
                          .gap(3.0f)
                          .rounded(8.0f)
                          .bg(active ? p.accent : p.surface_alt)
                          .border(1.0f, active ? p.accent : p.border)
                          .transition("background 140ms ease, border-color 140ms ease")
                          .cursor(Cursor::Hand)
                          .child(lbl(dm.label, 13.5f, active ? p.accent_fg : p.fg, FontWeight::Bold))
                          .child(lbl(dm.desc, 11.5f, active ? p.accent_fg : p.fg_muted,
                                     FontWeight::Regular, true));
        if (dm.full_width) {
            btn.grid_span(2, 1);
        }
        if (!active) {
            Style hv = btn.style();
            hv.bg = p.surface_hover;
            hv.border_color = p.accent_line;
            btn.hover_style(hv);
        }
        btn.on_click([&app, key = std::string(dm.key)] { app.select_dts_mode(key); });
        grid_box.child(btn);
    }
    modes_card.child(grid_box);
    page.child(modes_card);

    // 10-Band DTS Eagle-GEQ Card
    Element eq_card = panel(p, 16.0f, 12.0f);
    eq_card.child(switch_row(
        ui, "10-Bant Grafik Ekolayzır (DTS Eagle-GEQ)",
        "32 Hz ile 16 kHz arasında -12 dB / +12 dB aralığında PipeWire yerleşik peaking filtreleri.",
        app.draft_dts_eq, false, p, [&app](bool next) {
            app.draft_dts_eq = next;
            app.update_dts_options();
        }));

    Element eq_bank = row().full_width().justify_between().items_center().gap(6.0f).py(6.0f);
    for (std::size_t idx = 0; idx < kEagleGeqFreqs.size(); ++idx) {
        const int freq = kEagleGeqFreqs[idx];
        const int db = app.draft_eq_bands[idx];
        std::string f_txt = (freq >= 1000) ? (std::to_string(freq / 1000) + "k") : std::to_string(freq);

        Element col_fader = col().items_center().gap(6.0f).grow(1.0f).basis(px(0.0f));
        col_fader.child(mono_lbl(fmt_signed(db, " dB"), 11.0f,
                                 db == 0 ? p.fg_muted : p.accent_line, FontWeight::SemiBold));

        slider::SliderProps esp;
        esp.value = static_cast<float>(db);
        esp.min = -12.0f;
        esp.max = 12.0f;
        esp.step = 1.0f;
        esp.width = 28.0f;
        esp.height = 132.0f;
        esp.track_height = 5.0f;
        esp.thumb_size = 15.0f;
        esp.orientation = slider::SliderOrientation::Vertical;
        esp.state_key = "dts_eq_band_" + std::to_string(idx);
        esp.style.track_background = p.hex_surface_alt;
        esp.style.fill_background = p.hex_accent;
        esp.style.thumb_background = p.hex_fg;
        esp.style.thumb_border_color = p.hex_accent;
        esp.on_change = [&ui, &app, idx](float v) {
            app.draft_eq_bands[idx] = std::clamp(static_cast<int>(std::lround(v)), -12, 12);
            app.eq_dirty = true;
            ui.request_repaint();
        };
        col_fader.child(slider::build(esp, ui).cursor(Cursor::Hand));
        col_fader.child(mono_lbl(f_txt + " Hz", 10.5f, p.fg_muted, FontWeight::Regular));
        eq_bank.child(col_fader);
    }
    eq_card.child(eq_bank);

    Element eq_foot = row().full_width().justify_end().gap(10.0f);
    eq_foot.child(action_button("Sıfırla (0 dB)", p, false, false,
                                [&app] { app.reset_dts_eq(); }));
    eq_foot.child(action_button("Ekolayzırı Uygula", p, true, false,
                                [&app] { app.apply_dts_eq(); }));
    eq_card.child(eq_foot);
    page.child(eq_card);

    return page;
}

// ── Page 5: Sistem ve Pil ───────────────────────────────────────────────────

Element build_system_page(Ui& ui, AppState& app, const NitroPalette& p) {
    Element page = col().full_width().gap(16.0f);

    // Top Card: Auto Game Mode Automation
    Element gm_card = panel(p, 16.0f, 10.0f);
    Element gm_head = row().full_width().items_center().justify_between().gap(12.0f);
    gm_head.child(lbl("Oyun Algılama Otomasyonu (Auto Game Mode)", 15.5f, p.fg, FontWeight::Bold));
    std::string gm_status = "Durum: Kapalı";
    if (app.hw.daemon.game_mode_active) {
        gm_status = "Aktif Oyun Algılandı: " +
                    (app.hw.daemon.detected_game.empty() ? "oyun" : app.hw.daemon.detected_game);
    } else if (app.hw.daemon.game_mode_enabled) {
        gm_status = "Durum: Oyun bekleniyor (etkin)";
    }
    gm_head.child(mono_lbl(gm_status, 12.0f,
                           app.hw.daemon.game_mode_active ? p.ok : p.fg_muted,
                           FontWeight::SemiBold));
    gm_card.child(gm_head);

    gm_card.child(switch_row(
        ui, "Oyun başladığında otomatik Performans ve DTS oyun moduna geç", "",
        app.draft_game_mode.enabled, !app.hw.daemon.connected, p, [&app](bool next) {
            app.draft_game_mode.enabled = next;
            app.game_mode_dirty = true;
        }));
    gm_card.child(switch_row(
        ui, "GameMode (gamemoded) etkinliğini otomatik algıla", "",
        app.draft_game_mode.detect_gamemode, !app.hw.daemon.connected, p, [&app](bool next) {
            app.draft_game_mode.detect_gamemode = next;
            app.game_mode_dirty = true;
        }));

    Element gm_selects = row().full_width().wrap().gap(14.0f).pt(4.0f);
    auto labeled_select = [&](const std::string& caption, Element sel) {
        return col().gap(4.0f).child(lbl(caption, 12.0f, p.fg_muted, FontWeight::SemiBold)).child(sel);
    };

    gm_selects.child(labeled_select(
        "Oyun Profili",
        build_select(ui, "gm_profile", app.draft_game_mode.game_profile,
                     {{"performance", "Performans"}, {"turbo", "Turbo"}, {"balanced", "Dengeli"}},
                     175.0f, !app.hw.daemon.connected, p, [&app](std::string val) {
                         app.draft_game_mode.game_profile = std::move(val);
                         app.game_mode_dirty = true;
                     })));
    gm_selects.child(labeled_select(
        "Oyun Fan Modu",
        build_select(ui, "gm_fan", app.draft_game_mode.game_fan_mode,
                     {{"auto", "Otomatik"}, {"max", "Maksimum"}},
                     165.0f, !app.hw.daemon.connected, p, [&app](std::string val) {
                         app.draft_game_mode.game_fan_mode = std::move(val);
                         app.game_mode_dirty = true;
                     })));
    gm_selects.child(labeled_select(
        "Oyun DTS Modu",
        build_select(ui, "gm_dts", app.draft_game_mode.game_dts_mode,
                     {{"", "Değiştirme"}, {"shooter", "Oyun: Nişancı"}, {"rpg", "Oyun: RPG"},
                      {"strategy", "Oyun: Strateji"}, {"movie", "Film"}, {"music", "Müzik"}},
                     185.0f, !app.hw.daemon.connected, p, [&app](std::string val) {
                         app.draft_game_mode.game_dts_mode = std::move(val);
                         app.game_mode_dirty = true;
                     })));
    gm_card.child(gm_selects);

    Element proc_col = col().full_width().gap(5.0f).pt(4.0f);
    proc_col.child(lbl("İzlenen Süreçler (virgülle ayırın)", 12.0f, p.fg_muted, FontWeight::SemiBold));
    field::InputProps ip;
    ip.name = "gm_watched_procs";
    ip.value = app.draft_game_mode.watched_processes_csv;
    ip.placeholder = "gamescope, wine64-preloader, cs2, dota2, cyberpunk2077";
    ip.height = 38.0f;
    ip.size = 13.0f;
    ip.radius = 6.0f;
    ip.border = 1.0f;
    ip.border_color = p.hex_border;
    ip.background = p.hex_surface_alt;
    ip.text_color = p.hex_fg;
    ip.placeholder_color = p.hex_fg_muted;
    ip.disabled = !app.hw.daemon.connected;
    Element proc_input = field::build(ip);
    proc_input.on_text_change([&app](const std::string& v) {
        app.draft_game_mode.watched_processes_csv = v;
        app.game_mode_dirty = true;
    });
    proc_col.child(proc_input);
    gm_card.child(proc_col);

    Element gm_foot = row().full_width().justify_end().pt(4.0f);
    gm_foot.child(action_button("Oyun Otomasyonunu Kaydet", p, true, !app.hw.daemon.connected,
                                [&app] { app.save_game_mode(); }));
    gm_card.child(gm_foot);
    page.child(gm_card);

    // Two-column System Grid: Left (Battery + Hardware WMI), Right (EC Keyboard RGB)
    Element split = row().full_width().gap(16.0f).items_start().wrap();

    // Left column
    Element left_col = col().grow(1.0f).basis(px(360.0f)).gap(16.0f);

    auto feat_has = [&](const char* k) { return app.hw.features.find(k) != app.hw.features.end(); };
    auto feat_val = [&](const char* k) -> std::string {
        auto it = app.hw.features.find(k);
        return it != app.hw.features.end() ? it->second : "";
    };

    // Battery & Charge Card
    Element bat_card = panel(p, 16.0f, 8.0f);
    bat_card.child(lbl("Pil ve Şarj", 15.5f, p.fg, FontWeight::Bold));
    bat_card.child(switch_row(ui, "Optimize Pil Şarjı (%80 Sınırlayıcı)",
                              "Pil ömrünü korumak için şarjı %80 seviyesinde durdurur.",
                              feat_val("battery_limiter") == "1", !feat_has("battery_limiter"), p,
                              [&app](bool v) { app.toggle_feature("battery_limiter", v); }));
    bat_card.child(switch_row(ui, "Pil Kalibrasyonu",
                              "Yalnızca adaptör bağlıyken çalıştırın.",
                              feat_val("battery_calibration") == "1", !feat_has("battery_calibration"), p,
                              [&app](bool v) { app.toggle_feature("battery_calibration", v); }));

    Element usb_row = row().full_width().items_center().justify_between().gap(12.0f).pt(4.0f);
    usb_row.child(lbl("Kapalıyken USB Şarj Kesme Eşiği", 13.0f, p.fg, FontWeight::SemiBold, true)
                      .grow(1.0f));
    usb_row.child(build_select(
        ui, "usb_charge_cutoff", feat_has("usb_charging") ? feat_val("usb_charging") : "0",
        {{"0", "Kapalı (0%)"}, {"10", "%10"}, {"20", "%20"}, {"30", "%30"}},
        150.0f, !feat_has("usb_charging"), p,
        [&app](std::string val) { app.set_usb_charging(val); }));
    bat_card.child(usb_row);
    left_col.child(bat_card);

    // Hardware WMI Toggles Card
    Element hw_card = panel(p, 16.0f, 8.0f);
    hw_card.child(lbl("Donanım Ayarları (NitroSense 5.2.84 WMI)", 15.5f, p.fg, FontWeight::Bold));
    hw_card.child(switch_row(ui, "30 saniye sonra klavye arka ışığı kapanır", "",
                             feat_val("backlight_timeout") == "1", !feat_has("backlight_timeout"), p,
                             [&app](bool v) { app.toggle_feature("backlight_timeout", v); }));
    hw_card.child(switch_row(ui, "Sistem Önyükleme Etkisi (Animasyon ve Ses)", "",
                             feat_val("boot_animation_sound") == "1", !feat_has("boot_animation_sound"), p,
                             [&app](bool v) { app.toggle_feature("boot_animation_sound", v); }));
    hw_card.child(switch_row(ui, "Windows ve Menü Tuşu Kilidi", "",
                             feat_val("win_key_lock") == "1", !feat_has("win_key_lock"), p,
                             [&app](bool v) { app.toggle_feature("win_key_lock", v); }));

    const std::string lcd_v = feat_val("lcd_overdrive");
    const bool lcd_supported = feat_has("lcd_overdrive") && lcd_v != "255" && lcd_v != "-1";
    hw_card.child(switch_row(ui, "LCD Overdrive",
                             lcd_supported ? "Panel tepki süresini azaltır." : "Bu panelde donanım desteği yok.",
                             lcd_supported && lcd_v == "1", !lcd_supported, p,
                             [&app](bool v) { app.toggle_feature("lcd_overdrive", v); }));

    const bool mux_sup = feat_val("dgpu_mux_supported") == "1";
    Element mux_row = row().full_width().items_center().justify_between().gap(12.0f).pt(4.0f);
    mux_row.child(col()
                      .grow(1.0f)
                      .gap(2.0f)
                      .child(lbl("Grafik Modu (MUX)", 13.0f, mux_sup ? p.fg : p.fg_muted, FontWeight::SemiBold))
                      .child(lbl(mux_sup ? "Değişiklik yeniden başlatma gerektirebilir."
                                         : "Bu modelde MUX anahtarı desteklenmiyor.",
                                 11.5f, p.fg_muted, FontWeight::Regular, true)));
    mux_row.child(build_select(
        ui, "gpu_mux_mode", feat_has("gpu_mode") ? feat_val("gpu_mode") : "0",
        {{"0", "Hibrit / Optimus (0)"}, {"1", "Yalnızca Ayrık GPU (1)"}},
        190.0f, !mux_sup, p, [&app](std::string val) { app.set_gpu_mux_mode(val); }));
    hw_card.child(mux_row);
    left_col.child(hw_card);

    split.child(left_col);

    // Right column: EC Keyboard Backlight with Native BamboUI ColorPicker
    const bool is_native = (app.hw.backend == "nitrosense_wmi");
    Element kb_card = panel(p, 16.0f, 12.0f).w(px(340.0f)).shrink(0.0f);
    kb_card.child(lbl("Klavye Arka Işığı (EC WMI)", 15.5f, p.fg, FontWeight::Bold));
    if (!is_native) {
        kb_card.child(lbl("EC klavye efekti için nitrosense_wmi çekirdek modülü gereklidir.",
                          12.0f, p.fg_muted, FontWeight::Regular, true));
    }

    Element mode_r = row().full_width().items_center().justify_between().gap(8.0f);
    mode_r.child(lbl("Efekt Modu", 13.0f, p.fg, FontWeight::SemiBold));
    mode_r.child(build_select(
        ui, "kb_effect_mode", std::to_string(app.kb_mode),
        {{"0", "Sabit (0)"}, {"1", "Nefes (1)"}, {"2", "Neon (2)"},
         {"3", "Dalga (3)"}, {"4", "Kayma (4)"}, {"5", "Yakınlaştırma (5)"}},
        180.0f, !is_native, p, [&app](std::string val) {
            try { app.kb_mode = std::stoi(val); } catch (...) {}
        }));
    kb_card.child(mode_r);

    auto kb_slider = [&](const std::string& label, const std::string& key,
                         int& target, int max_v, const std::string& suffix) {
        Element r = col().full_width().gap(4.0f);
        Element top = row().full_width().justify_between();
        top.child(lbl(label, 12.5f, p.fg, FontWeight::SemiBold));
        top.child(mono_lbl(std::to_string(target) + suffix, 12.0f, p.fg_muted, FontWeight::Bold));
        r.child(top);

        slider::SliderProps sp;
        sp.value = static_cast<float>(target);
        sp.min = 0.0f;
        sp.max = static_cast<float>(max_v);
        sp.step = 1.0f;
        sp.width = 304.0f;
        sp.height = 24.0f;
        sp.disabled = !is_native;
        sp.state_key = key;
        sp.style.track_background = p.hex_surface_alt;
        sp.style.fill_background = p.hex_accent;
        sp.style.thumb_background = p.hex_fg;
        sp.on_change = [&target](float v) { target = static_cast<int>(std::lround(v)); };
        r.child(slider::build(sp, ui).cursor(is_native ? Cursor::Hand : Cursor::Arrow));
        return r;
    };

    kb_card.child(kb_slider("Parlaklık", "kb_brightness", app.kb_brightness, 100, "%"));
    kb_card.child(kb_slider("Efekt Hızı", "kb_speed", app.kb_speed, 9, " / 9"));

    // Native BamboUI HSV Color Picker
    colorpicker::ColorPickerProps cp;
    cp.state_key = "kb_rgb_color";
    cp.value = ui.state().get_string("kb_rgb_color", app.kb_color_hex);
    cp.width = 304;
    cp.compact = true;
    cp.show_alpha = false;
    cp.show_preview = true;
    cp.show_presets = true;
    cp.disabled = !is_native;
    cp.presets = {
        "#c81024", "#ff2432", "#ff761a", "#ffb800", "#22c55e", "#00c2ff",
        "#3b82f6", "#a855f7", "#ffffff", "#e5e7eb", "#64748b", "#000000"
    };
    cp.style.panel_background = p.hex_bg;
    cp.style.panel_border_color = p.hex_border;
    cp.style.panel_shadow = false;
    cp.style.preset_columns = 6;
    kb_card.child(colorpicker::build(ui, cp));

    Element kb_foot = row().full_width().justify_end();
    kb_foot.child(action_button("Klavyeye Uygula", p, true, !is_native, [&ui, &app] {
        std::string hex = ui.state().get_string("kb_rgb_color", app.kb_color_hex);
        app.apply_kb_backlight(hex);
    }));
    kb_card.child(kb_foot);

    split.child(kb_card);
    page.child(split);
    return page;
}

} // namespace

Element build_root_view(Ui& ui, AppState& app) {
    const NitroPalette p = get_palette(app.dark_theme);

    // Ensure host theme matches our active Dark/Light palette
    Theme desired = make_bamboo_theme(app.dark_theme);
    ui.theme() = desired;
    Theme::set(desired);

    Element root = row().size_full().bg(p.bg);
    root.child(build_sidebar(ui, app, p));

    // Right main workspace: optional top banner + scrollable active page
    Element main_col = col()
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .h(pct(100.0f))
                           .p(18.0f)
                           .gap(14.0f);

    if (app.banner.visible) {
        main_col.child(build_banner(ui, app, p));
    }

    scroll::ScrollProps sc;
    sc.key = "main_workspace_scroll_" + std::to_string(static_cast<int>(app.active_tab));
    sc.axis = ScrollAxis::Vertical;
    sc.mode = ScrollbarMode::Auto;
    sc.reserve_space = true;
    sc.width = 5.0f;
    sc.hover_width = 8.0f;

    Element viewport = scroll::build(sc)
                           .grow(1.0f)
                           .basis(px(0.0f))
                           .full_width()
                           .pr(6.0f);

    switch (app.active_tab) {
        case NavTab::Home:    viewport.child(build_home_page(ui, app, p)); break;
        case NavTab::Fan:     viewport.child(build_fan_page(ui, app, p)); break;
        case NavTab::Monitor: viewport.child(build_monitor_page(ui, app, p)); break;
        case NavTab::Audio:   viewport.child(build_audio_page(ui, app, p)); break;
        case NavTab::System:  viewport.child(build_system_page(ui, app, p)); break;
    }

    main_col.child(viewport);
    root.child(main_col);
    return root;
}

void register_global_shortcuts(Ui& ui, AppState& app) {
    ui.add_global_key_handler([&ui, &app](const GlobalKeyEvent& ev) -> KeyResult {
        if (!ev.pressed()) return {};

        if (ev.ctrl() && ev.key == kKeyQ) {
            ui.window_close();
            return {true, true};
        }
        if (ev.ctrl() && ev.key == kKeyT) {
            app.toggle_theme(ui);
            return {true, true};
        }
        if (ev.ctrl() && ev.key == kKeyR) {
            app.trigger_refresh();
            return {true, true};
        }
        if (ev.key == kKeyEscape) {
            if (app.banner.visible) {
                app.dismiss_banner();
                ui.request_repaint();
                return {true, false};
            }
            return {};
        }

        // Do not hijack plain keys when user is editing a text field
        if (ui.text_input_focused()) return {};

        if (ev.key >= kKey1 && ev.key <= kKey5) {
            const int idx = ev.key - kKey1;
            app.focused_nav_index = idx;
            app.set_tab(static_cast<NavTab>(idx));
            ui.request_repaint();
            return {true, true};
        }
        if (ev.key == kKeyTab) {
            const int dir = ev.shift() ? -1 : 1;
            if (app.focused_nav_index < 0) {
                app.focused_nav_index = static_cast<int>(app.active_tab);
            }
            app.focused_nav_index = (app.focused_nav_index + dir + 5) % 5;
            ui.request_repaint();
            return {true, true};
        }
        if ((ev.key == kKeyEnter || ev.key == kKeySpace) && app.focused_nav_index >= 0) {
            app.set_tab(static_cast<NavTab>(app.focused_nav_index));
            ui.request_repaint();
            return {true, true};
        }
        return {};
    });
}

} // namespace nitrosense
