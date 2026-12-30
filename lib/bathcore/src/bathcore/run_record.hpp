// What describes a run: its controller, settings and recipe. The ESP32 keeps one record per run in
// the settings flash (NVS), and sends them along with the log.
#pragma once

#include <ArduinoJson.h>

#include <bathcore/controller_data.hpp>
#include <bathcore/run_json.hpp>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bath {

struct RunRecord {
    // The layout in the flash: this, then the settings, then the pieces. Little-endian.
    struct Head {
        std::uint16_t version = kVersion;
        std::uint16_t number = 0;       // of the run
        std::uint32_t start_time = 0;   // seconds since 1970, or 0 if the clock wasn't set
        std::uint32_t first_entry = 0;  // number of the log entry that came next
        float hold_below_C = 0;
        std::uint16_t layout = 0;  // layout_code() of the controller's table
        std::uint8_t n_settings = 0;
        std::uint8_t n_pieces = 0;
        char controller[16]{};  // filled up with zeros
    };
    struct Setting {
        char name[16];
        float value;
    };
    struct SavedPiece {
        float T_C;  // at the start
        float rate_C_per_h;
        std::uint32_t start_cs;  // hundredths of a second since the start of the run
    };
    // Raise this if anything above changes.
    static constexpr std::uint16_t kVersion = 1;
    static constexpr std::size_t kMaxSize = sizeof(Head) + RunPlan::kMaxSettings * sizeof(Setting) +
                                            Recipe::kMaxPieces * sizeof(SavedPiece);

    Head head;
    std::vector<Setting> settings;  // in the controller's own order
    std::vector<SavedPiece> pieces;

    RunRecord() = default;
    // The plan must be valid.
    RunRecord(const RunPlan& plan, std::uint32_t start_time, std::uint32_t first_entry) {
        const bathsim::ControllerApi& controller = *plan.controller;
        head.number = plan.number;
        head.start_time = start_time;
        head.first_entry = first_entry;
        head.hold_below_C = static_cast<float>(plan.hold_below_C);
        head.layout = layout_code(data_table(controller));
        copy_name(head.controller, controller.name);
        for (int i = 0; i < controller.n_params; ++i) {
            Setting setting{};
            copy_name(setting.name, controller.params[i].name);
            setting.value = static_cast<float>(plan.settings[i]);
            settings.push_back(setting);
        }
        for (int i = 0; i < plan.recipe.size(); ++i) {
            const Piece& p = plan.recipe[i];
            pieces.push_back({static_cast<float>(p.T_C), static_cast<float>(p.rate_C_per_h),
                              static_cast<std::uint32_t>(std::llround(p.start_s * 100))});
        }
        head.n_settings = static_cast<std::uint8_t>(settings.size());
        head.n_pieces = static_cast<std::uint8_t>(pieces.size());
    }

    std::vector<std::uint8_t> bytes() const {
        std::vector<std::uint8_t> all;
        auto add = [&all](const void* data, std::size_t size) {
            const std::uint8_t* from = static_cast<const std::uint8_t*>(data);
            all.insert(all.end(), from, from + size);
        };
        add(&head, sizeof(head));
        add(settings.data(), settings.size() * sizeof(Setting));
        add(pieces.data(), pieces.size() * sizeof(SavedPiece));
        return all;
    }

    // False if the bytes are something else.
    bool read(const std::vector<std::uint8_t>& all) {
        if (all.size() < sizeof(head)) return false;
        std::memcpy(&head, all.data(), sizeof(head));
        const std::size_t size = sizeof(head) + head.n_settings * sizeof(Setting) +
                                 head.n_pieces * sizeof(SavedPiece);
        if (head.version != kVersion || all.size() != size) return false;
        settings.resize(head.n_settings);
        pieces.resize(head.n_pieces);
        const std::uint8_t* from = all.data() + sizeof(head);
        if (!settings.empty()) std::memcpy(settings.data(), from, head.n_settings * sizeof(Setting));
        from += head.n_settings * sizeof(Setting);
        if (!pieces.empty()) std::memcpy(pieces.data(), from, head.n_pieces * sizeof(SavedPiece));
        return true;
    }

    // The plan to go on with. Null if this firmware can't carry it out.
    Plan plan() const {
        auto plan = std::make_shared<RunPlan>();
        plan->number = head.number;
        plan->hold_below_C = short_number(head.hold_below_C);
        plan->controller = find_controller(text(head.controller).c_str());
        if (!plan->controller || plan->controller->n_params > RunPlan::kMaxSettings) return nullptr;
        for (int i = 0; i < plan->controller->n_params; ++i) {
            plan->settings[i] = default_setting(*plan->controller, i);
        }
        for (const Setting& setting : settings) {
            int found = -1;
            for (int i = 0; i < plan->controller->n_params; ++i) {
                if (text(setting.name) == plan->controller->params[i].name) found = i;
            }
            if (found < 0) return nullptr;
            plan->settings[found] = short_number(setting.value);
        }
        for (const SavedPiece& p : pieces) {
            if (!plan->recipe.piece({p.start_cs / 100.0, short_number(p.T_C), p.rate_C_per_h})) {
                return nullptr;
            }
        }
        return plan->is_valid() ? plan : nullptr;
    }

    void write(JsonObject json) const {
        json["number"] = head.number;
        json["start_time"] = head.start_time;
        json["controller"] = text(head.controller);
        json["layout"] = head.layout;
        json["hold_below_C"] = short_number(head.hold_below_C);
        const JsonObject values = json["settings"].to<JsonObject>();
        for (const Setting& s : settings) values[text(s.name)] = short_number(s.value);
        const JsonArray list = json["pieces"].to<JsonArray>();
        for (const SavedPiece& p : pieces) {
            const JsonObject piece = list.add<JsonObject>();
            piece["start_s"] = p.start_cs / 100.0;
            piece["T_C"] = short_number(p.T_C);
            piece["rate_C_per_h"] = short_number(p.rate_C_per_h);
        }
    }

private:
    static void copy_name(char (&to)[16], const char* name) {
        for (int i = 0; i < 16 && name[i]; ++i) to[i] = name[i];
    }
    static std::string text(const char (&name)[16]) {
        std::size_t n = 0;
        while (n < 16 && name[n]) ++n;
        return std::string(name, n);
    }
};
static_assert(sizeof(RunRecord::Head) == 36 && sizeof(RunRecord::Setting) == 20 &&
              sizeof(RunRecord::SavedPiece) == 12);

// How each controller divides its bytes in the log.
inline void write_data_tables(JsonArray json) {
    for (int i = 0; i < controller_count(); ++i) {
        const DataTable table = data_table(controller_at(i));
        const JsonObject entry = json.add<JsonObject>();
        entry["name"] = controller_at(i).name;
        entry["layout"] = layout_code(table);
        const JsonArray fields = entry["controller_data"].to<JsonArray>();
        for (int j = 0; j < table.count; ++j) {
            const JsonObject field = fields.add<JsonObject>();
            field["name"] = table.fields[j].name;
            field["type"] = kDataTypeNames[static_cast<int>(table.fields[j].type)];
            field["scale"] = table.fields[j].scale;
        }
    }
}

// Saves records in the settings flash. The flash itself is a template, so tests can use a fake one:
//   bool save(int slot, const std::vector<std::uint8_t>& bytes), which keeps the old ones if it fails
//   std::vector<std::uint8_t> load(int slot), empty if there is nothing
//   void remove(int slot)
template <class Flash>
class RunRecords {
public:
    static constexpr int kKept = 8;  // the last runs
    explicit RunRecords(Flash& flash) : flash_(flash) {}

    // Takes the place of the oldest one. If there is no room, more old ones have to go.
    bool save(const RunRecord& record) {
        const std::vector<std::uint8_t> bytes = record.bytes();
        const int slot = record.head.number % kKept;
        bool saved = flash_.save(slot, bytes);
        for (int i = 1; !saved && i < kKept; ++i) {
            const int older = (record.head.number + i) % kKept;
            if (flash_.load(older).empty()) continue;
            flash_.remove(older);
            saved = flash_.save(slot, bytes);
        }
        return saved;
    }

    bool load(std::uint16_t number, RunRecord& record) const {
        return record.read(flash_.load(number % kKept)) && record.head.number == number;
    }

    // The runs that entries of the log from this number on can belong to, oldest first.
    std::vector<RunRecord> since(std::uint32_t entry) const {
        std::vector<RunRecord> found;
        for (int slot = 0; slot < kKept; ++slot) {
            RunRecord record;
            if (!record.read(flash_.load(slot))) continue;
            auto at = found.begin();
            while (at != found.end() && at->head.first_entry <= record.head.first_entry) ++at;
            found.insert(at, record);
        }
        // A run ends before the next one starts, but its last readings may still be on their way
        // into the log then.
        constexpr std::uint32_t kLate = 100;
        std::size_t over = 0;
        while (over + 1 < found.size() && found[over + 1].head.first_entry + kLate < entry) ++over;
        found.erase(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(over));
        return found;
    }

    void clear() {
        for (int slot = 0; slot < kKept; ++slot) flash_.remove(slot);
    }

private:
    Flash& flash_;
};

}  // namespace bath
