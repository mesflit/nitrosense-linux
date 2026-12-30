#pragma once

#include "backend_client.hpp"
#include "theme.hpp"

#include <bamboo/canvas/Canvas2D.hpp>

#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nitrosense {

struct ChartSeries {
    std::string label;
    bamboo::Color color;
    const std::deque<std::optional<double>>* samples = nullptr;
};

void render_telemetry_gauge(bamboo::canvas::Canvas2D& g, float w, float h,
                            const std::string& title, std::optional<double> value,
                            const std::string& unit, double max_val,
                            bamboo::Color arc_color, const NitroPalette& p);

void render_live_chart(bamboo::canvas::Canvas2D& g, float w, float h,
                       const std::string& title, const std::string& unit, double y_max,
                       const std::vector<ChartSeries>& series, const NitroPalette& p);

void render_fan_curve_canvas(bamboo::canvas::Canvas2D& g, float w, float h,
                             const FanCurveConfig& cfg, std::optional<double> live_cpu_t,
                             std::optional<double> live_gpu_t, const NitroPalette& p);

} // namespace nitrosense
