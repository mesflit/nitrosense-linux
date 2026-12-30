#include "charts.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace nitrosense {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

std::string fmt_int(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.0f", std::round(v));
    return buf;
}
} // namespace

void render_telemetry_gauge(bamboo::canvas::Canvas2D& g, float w, float h,
                            const std::string& title, std::optional<double> value,
                            const std::string& unit, double max_val,
                            bamboo::Color arc_color, const NitroPalette& p) {
    g.clear();
    g.reset_state();

    const float side = std::max(54.0f, std::min(w - 22.0f, h - 40.0f));
    const float radius = side * 0.5f;
    const float cx = w * 0.5f;
    const float cy = (h - 22.0f) * 0.5f + 4.0f;

    // 240-degree sweep from 150 deg (bottom-left) clockwise to 390 deg (bottom-right)
    const float start_rad = 150.0f * kDegToRad;
    const float sweep_rad = 240.0f * kDegToRad;

    // Track arc
    g.set_stroke(p.border_subtle);
    g.set_line_width(7.5f);
    g.begin_path();
    g.arc(cx, cy, radius, start_rad, start_rad + sweep_rad, false);
    g.stroke();

    // Active value arc
    if (value.has_value() && max_val > 0.0) {
        const float ratio = static_cast<float>(std::clamp(*value / max_val, 0.0, 1.0));
        if (ratio > 0.005f) {
            g.set_stroke(arc_color);
            g.set_line_width(7.5f);
            g.begin_path();
            g.arc(cx, cy, radius, start_rad, start_rad + sweep_rad * ratio, false);
            g.stroke();
        }
    }

    // Center monospace numeric reading
    std::string val_txt = "--";
    if (value.has_value()) {
        if (unit == "RPM") {
            val_txt = fmt_int(*value);
        } else {
            val_txt = fmt_int(*value) + unit;
        }
    }
    g.set_fill(p.fg);
    g.set_font(18.0f, true);
    g.set_text_align(bamboo::canvas::CanvasTextAlign::Center);
    g.fill_text(val_txt, cx, cy + 5.0f);

    if (unit == "RPM") {
        g.set_fill(p.fg_muted);
        g.set_font(10.5f, false);
        g.fill_text("RPM", cx, cy + 20.0f);
    }

    // Bottom label
    g.set_fill(p.fg);
    g.set_font(12.0f, true);
    g.fill_text(title, cx, h - 7.0f);
}

void render_live_chart(bamboo::canvas::Canvas2D& g, float w, float h,
                       const std::string& title, const std::string& unit, double y_max,
                       const std::vector<ChartSeries>& series, const NitroPalette& p) {
    g.clear();
    g.reset_state();

    const float pad_l = 48.0f;
    const float pad_r = 14.0f;
    const float pad_t = 30.0f;
    const float pad_b = 20.0f;
    const float plot_w = std::max(40.0f, w - pad_l - pad_r);
    const float plot_h = std::max(40.0f, h - pad_t - pad_b);
    const float plot_r = pad_l + plot_w;
    const float plot_b = pad_t + plot_h;

    // Plot background
    g.set_fill(p.bg);
    g.fill_round_rect(pad_l, pad_t, plot_w, plot_h, 6.0f);

    // Title left
    g.set_fill(p.fg);
    g.set_font(13.0f, true);
    g.set_text_align(bamboo::canvas::CanvasTextAlign::Left);
    g.fill_text(title, pad_l, 18.0f);

    // Live legend right
    float lx = plot_r;
    g.set_font(11.5f, true);
    g.set_text_align(bamboo::canvas::CanvasTextAlign::Right);
    for (auto it = series.rbegin(); it != series.rend(); ++it) {
        std::optional<double> latest;
        if (it->samples && !it->samples->empty()) latest = it->samples->back();
        std::string txt = it->label + ": " + (latest ? (fmt_int(*latest) + unit) : std::string("--"));
        g.set_fill(it->color);
        g.fill_text(txt, lx, 18.0f);
        lx -= (g.measure_text(txt) + 18.0f);
    }

    // Horizontal guide lines (0%, 25%, 50%, 75%, 100%)
    g.set_font(10.5f, false);
    g.set_text_align(bamboo::canvas::CanvasTextAlign::Right);
    for (int i = 0; i <= 4; ++i) {
        const float frac = static_cast<float>(i) / 4.0f;
        const float y = plot_b - frac * plot_h;
        g.set_stroke(p.border_subtle);
        g.set_line_width(1.0f);
        g.draw_line(pad_l, y, plot_r, y);
        if (i == 0 || i == 2 || i == 4) {
            g.set_fill(p.fg_muted);
            g.fill_text(fmt_int(y_max * frac), pad_l - 8.0f, y + 3.5f);
        }
    }

    // Plot border
    g.set_stroke(p.border_subtle);
    g.set_line_width(1.0f);
    g.stroke_rect(pad_l, pad_t, plot_w, plot_h, 6.0f);

    // Series polylines
    for (const auto& s : series) {
        if (!s.samples || s.samples->empty()) continue;
        const std::size_t n = s.samples->size();
        const float denom = static_cast<float>(std::max<std::size_t>(1, n - 1));

        std::vector<bamboo::canvas::CanvasPoint> segment;
        segment.reserve(n);

        auto flush_segment = [&]() {
            if (segment.size() >= 2) {
                g.set_stroke(s.color);
                g.set_line_width(2.2f);
                g.stroke_polygon(segment, false);
            } else if (segment.size() == 1) {
                g.set_fill(s.color);
                g.fill_circle(segment[0].x, segment[0].y, 2.5f);
            }
            segment.clear();
        };

        for (std::size_t i = 0; i < n; ++i) {
            const auto& v = (*s.samples)[i];
            if (!v.has_value()) {
                flush_segment();
                continue;
            }
            const float x = pad_l + (static_cast<float>(i) / denom) * plot_w;
            const float clamped = static_cast<float>(std::clamp(*v, 0.0, y_max));
            const float y = plot_b - (clamped / static_cast<float>(y_max)) * plot_h;
            segment.push_back({x, y});
        }
        flush_segment();
    }
}

void render_fan_curve_canvas(bamboo::canvas::Canvas2D& g, float w, float h,
                             const FanCurveConfig& cfg, std::optional<double> live_cpu_t,
                             std::optional<double> live_gpu_t, const NitroPalette& p) {
    g.clear();
    g.reset_state();

    const float pad_l = 46.0f;
    const float pad_r = 16.0f;
    const float pad_t = 30.0f;
    const float pad_b = 26.0f;
    const float plot_w = std::max(80.0f, w - pad_l - pad_r);
    const float plot_h = std::max(60.0f, h - pad_t - pad_b);
    const float plot_r = pad_l + plot_w;
    const float plot_b = pad_t + plot_h;

    // Background
    g.set_fill(p.bg);
    g.fill_round_rect(pad_l, pad_t, plot_w, plot_h, 6.0f);

    // Header
    g.set_fill(p.fg);
    g.set_font(12.5f, true);
    g.set_text_align(bamboo::canvas::CanvasTextAlign::Left);
    g.fill_text("Sıcaklık (°C) -> Hedef Fan (%)", pad_l, 18.0f);

    // Legend
    g.set_font(11.5f, true);
    g.set_text_align(bamboo::canvas::CanvasTextAlign::Right);
    g.set_fill(p.chart_gpu);
    g.fill_text("GPU Eğrisi", plot_r, 18.0f);
    g.set_fill(p.chart_cpu);
    g.fill_text("CPU Eğrisi", plot_r - 96.0f, 18.0f);

    // Horizontal Y grid (0..100%)
    g.set_font(10.5f, false);
    g.set_text_align(bamboo::canvas::CanvasTextAlign::Right);
    for (int pct : {0, 25, 50, 75, 100}) {
        const float y = plot_b - (static_cast<float>(pct) / 100.0f) * plot_h;
        g.set_stroke(p.border_subtle);
        g.set_line_width(1.0f);
        g.draw_line(pad_l, y, plot_r, y);
        g.set_fill(p.fg_muted);
        g.fill_text(std::to_string(pct) + "%", pad_l - 8.0f, y + 3.5f);
    }

    // Vertical X grid (30..100 C)
    const float t_min = 30.0f;
    const float t_max = 100.0f;
    auto to_xy = [&](float temp_c, float pct) -> bamboo::canvas::CanvasPoint {
        const float tx = std::clamp(temp_c, t_min, t_max);
        const float ty = std::clamp(pct, 0.0f, 100.0f);
        return {
            pad_l + ((tx - t_min) / (t_max - t_min)) * plot_w,
            plot_b - (ty / 100.0f) * plot_h,
        };
    };

    g.set_text_align(bamboo::canvas::CanvasTextAlign::Center);
    for (int tc : {30, 45, 60, 75, 90, 100}) {
        const float x = to_xy(static_cast<float>(tc), 0.0f).x;
        g.set_stroke(p.border_subtle);
        g.set_line_width(1.0f);
        g.draw_line(x, pad_t, x, plot_b);
        g.set_fill(p.fg_muted);
        g.fill_text(std::to_string(tc) + "°", x, plot_b + 15.0f);
    }

    // Live vertical temperature markers (segmented ticks)
    auto draw_live_marker = [&](std::optional<double> t, bamboo::Color col) {
        if (!t || *t <= 0.0) return;
        const float x = to_xy(static_cast<float>(*t), 0.0f).x;
        g.set_stroke(col);
        g.set_line_width(1.4f);
        for (float y = pad_t + 3.0f; y < plot_b - 3.0f; y += 9.0f) {
            g.draw_line(x, y, x, std::min(plot_b - 2.0f, y + 4.5f));
        }
    };
    draw_live_marker(live_cpu_t, p.chart_cpu);
    draw_live_marker(live_gpu_t, p.chart_gpu);

    // Curves + point dots
    auto draw_curve = [&](std::array<CurvePoint, 6> pts, bamboo::Color col) {
        std::sort(pts.begin(), pts.end(),
                  [](const CurvePoint& a, const CurvePoint& b) { return a.temp_c < b.temp_c; });
        std::vector<bamboo::canvas::CanvasPoint> poly;
        poly.reserve(pts.size());
        for (const auto& pt : pts) {
            poly.push_back(to_xy(static_cast<float>(pt.temp_c), static_cast<float>(pt.speed_pct)));
        }
        g.set_stroke(col);
        g.set_line_width(2.4f);
        g.stroke_polygon(poly, false);

        for (const auto& xy : poly) {
            g.set_fill(p.surface);
            g.fill_circle(xy.x, xy.y, 5.2f);
            g.set_fill(col);
            g.fill_circle(xy.x, xy.y, 3.6f);
        }
    };

    draw_curve(cfg.cpu_points, p.chart_cpu);
    draw_curve(cfg.gpu_points, p.chart_gpu);

    // Frame outline
    g.set_stroke(p.border_subtle);
    g.set_line_width(1.0f);
    g.stroke_rect(pad_l, pad_t, plot_w, plot_h, 6.0f);
}

} // namespace nitrosense
