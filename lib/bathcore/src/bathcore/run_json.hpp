// A run as JSON, the way the web API takes it and gives it back:
//
//   {"target": 45}                                         one temperature, or
//   {"segments": [{"kind": "step", "to_C": 55, "duration_h": 4},
//                 {"kind": "ramp", "to_C": 45, "rate_C_per_h": 0.25},
//                 {"kind": "hold", "duration_h": 2}]}      as in the simulator, or
//   {"points": {"t_h": [0, 24, 72], "T_C": [55, 54, 35]}}  joined by straight lines
//
// "hold_below_C" (default 0.5) is how far the bath may fall below the recipe before it is held.
// "controller" and "settings" are optional: {"controller": "firmware_pid", "settings": {"Kp": 0.1}}
#pragma once

#include <ArduinoJson.h>

#include <bathcore/bath_control.hpp>
#include <controller_list.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace bath {

// The number a float was made from. The float nearest to 0.1 is 0.100000001, which is enough to be
// above a limit of 0.1, so take the short number that was meant.
inline double short_number(float value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.7g", static_cast<double>(value));
    return std::strtod(text, nullptr);
}

// A number, or NaN if it is missing or something else.
inline double json_number(JsonVariantConst value) {
    if (!value.is<double>()) return NAN;
    const double number = value.as<double>();
    if (number != value.as<float>()) return number;
    return short_number(value.as<float>());  // ArduinoJson keeps few digits as float
}

namespace detail {

inline std::string read_segments(JsonArrayConst segments, Recipe& recipe) {
    int i = 0;
    for (JsonVariantConst s : segments) {
        const char* kind = s["kind"] | "";
        const double to_C = json_number(s["to_C"]);
        const double hours = json_number(s["duration_h"]);
        const bool ok = std::strcmp(kind, "step") == 0   ? recipe.step(to_C, hours)
                        : std::strcmp(kind, "hold") == 0 ? recipe.hold(hours)
                        : std::strcmp(kind, "ramp") == 0
                            ? recipe.ramp(to_C, json_number(s["rate_C_per_h"]))
                            : false;
        if (!ok) {
            return "Segment " + std::to_string(i + 1) +
                   " isn't possible. The first must be a step. A step needs to_C (0 to 80) and "
                   "duration_h, a ramp to_C and rate_C_per_h, a hold duration_h. At most 64 "
                   "segments and 2000 h";
        }
        ++i;
    }
    return i ? "" : "The recipe has no segments";
}

inline std::string read_points(JsonVariantConst points, Recipe& recipe) {
    const JsonArrayConst t_h = points["t_h"], T_C = points["T_C"];
    if (t_h.size() == 0 || t_h.size() != T_C.size()) {
        return "points needs the lists t_h and T_C, equally long";
    }
    for (std::size_t i = 0; i < t_h.size(); ++i) {
        if (!recipe.point(json_number(t_h[i]), json_number(T_C[i]))) {
            return "Point " + std::to_string(i + 1) +
                   " isn't possible. Times mustn't go back or pass 2000 h, temperatures must be 0 "
                   "to 80 C, and there can be at most 64 lines";
        }
    }
    return "";
}

}  // namespace detail

// Changes the settings that are named. Returns what is wrong, or "".
inline std::string read_settings(JsonVariantConst settings, RunPlan& plan) {
    for (JsonPairConst pair : settings.as<JsonObjectConst>()) {
        int found = -1;
        for (int i = 0; i < plan.controller->n_params; ++i) {
            if (pair.key() == plan.controller->params[i].name) found = i;
        }
        const std::string name = pair.key().c_str();
        if (found < 0) return "This controller has no setting " + name;
        const bathsim::ParamInfo& info = plan.controller->params[found];
        const double value = json_number(pair.value());
        if (!(value >= info.min && value <= info.max)) {
            return name + " is outside its limits";
        }
        plan.settings[found] = value;
    }
    return "";
}

// Everything but the number of the run. Returns what is wrong, or "".
inline std::string read_plan(JsonVariantConst json, RunPlan& plan) {
    plan = RunPlan();
    std::string error;
    if (json["segments"].is<JsonArrayConst>()) {
        error = detail::read_segments(json["segments"], plan.recipe);
    } else if (json["points"].is<JsonObjectConst>()) {
        error = detail::read_points(json["points"], plan.recipe);
    } else {
        plan.recipe = Recipe::constant(json_number(json["target"]));
        if (plan.recipe.empty()) error = "The target must be a number from 0 to 80 C";
    }
    if (!error.empty()) return error;

    if (!json["hold_below_C"].isNull()) plan.hold_below_C = json_number(json["hold_below_C"]);
    if (!(plan.hold_below_C >= RunPlan::kMinHoldBelow_C &&
          plan.hold_below_C <= RunPlan::kMaxHoldBelow_C)) {
        return "hold_below_C must be from 0.2 to 80";
    }

    plan.controller = find_controller(json["controller"] | "firmware_pid");
    if (!plan.controller) return "There is no controller with this name";
    for (int i = 0; i < plan.controller->n_params; ++i) {
        plan.settings[i] = default_setting(*plan.controller, i);
    }
    return read_settings(json["settings"], plan);
}

// Writes a plan so that read_plan() makes the same one from it.
inline void write_plan(const RunPlan& plan, JsonObject json) {
    json["number"] = plan.number;
    json["hold_below_C"] = plan.hold_below_C;
    json["controller"] = plan.controller->name;
    const JsonObject settings = json["settings"].to<JsonObject>();
    for (int i = 0; i < plan.controller->n_params; ++i) {
        settings[plan.controller->params[i].name] = plan.settings[i];
    }
    const JsonArray t_h = json["points"]["t_h"].to<JsonArray>();
    const JsonArray T_C = json["points"]["T_C"].to<JsonArray>();
    const Recipe& recipe = plan.recipe;
    for (int i = 0; i < recipe.size(); ++i) {
        const Piece& p = recipe[i];
        t_h.add(p.start_s / 3600);
        T_C.add(p.T_C);
        if (i + 1 == recipe.size()) break;
        const double end_s = recipe[i + 1].start_s;
        const double end_C = p.T_C + p.rate_C_per_h * (end_s - p.start_s) / 3600;
        if (std::fabs(end_C - recipe[i + 1].T_C) > 1e-6) {  // the next one starts with a jump
            t_h.add(end_s / 3600);
            T_C.add(end_C);
        }
    }
}

}  // namespace bath
