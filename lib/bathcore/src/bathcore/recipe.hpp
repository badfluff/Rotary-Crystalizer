// The target temperature over a whole run: steps, ramps and holds, with the same meaning as in the
// simulator (src/bathsim/profiles/recipe.py). test/test_recipe compares the two.
#pragma once

#include <cmath>

namespace bath {

// A straight stretch of target. It lasts until the next piece starts.
struct Piece {
    double start_s = 0;
    double T_C = 0;           // at the start
    double rate_C_per_h = 0;  // negative while cooling
};

class Recipe {
public:
    static constexpr double kMin_C = 0;
    static constexpr double kMax_C = 80;
    static constexpr double kMaxLength_h = 2000;
    static constexpr double kMinRate_C_per_h = 0.0001;
    static constexpr double kMaxRate_C_per_h = 1000;
    static constexpr int kMaxPieces = 65;  // 64 segments, and the final target that holds

    static bool target_ok(double T_C) { return T_C >= kMin_C && T_C <= kMax_C; }  // false for NaN

    static Recipe constant(double T_C) {
        Recipe r;
        if (target_ok(T_C)) r.add({0, T_C, 0});
        return r;
    }

    // --- Build it segment by segment. Each returns false and changes nothing if it isn't allowed.
    // The first segment must be a step. ---

    // Jump to a temperature and stay there.
    bool step(double to_C, double hours) {
        return target_ok(to_C) && segment({end_s_, to_C, 0}, hours, to_C);
    }
    // Stay at the current target.
    bool hold(double hours) { return n_ > 0 && segment({end_s_, last_C(), 0}, hours, last_C()); }
    // Move at a steady rate, which is always positive.
    bool ramp(double to_C, double rate_C_per_h) {
        if (n_ == 0 || !target_ok(to_C)) return false;
        if (!(rate_C_per_h >= kMinRate_C_per_h && rate_C_per_h <= kMaxRate_C_per_h)) return false;
        const double from_C = last_C();
        const double hours = std::fabs(to_C - from_C) / rate_C_per_h;
        const double rate = hours == 0 ? 0 : to_C > from_C ? rate_C_per_h : -rate_C_per_h;
        return segment({end_s_, from_C, rate}, hours, to_C);
    }
    // Or point by point, joined by straight lines. The first temperature holds before the first
    // point. Two points at the same time make a jump.
    bool point(double t_h, double T_C) {
        if (!(t_h >= 0 && t_h <= kMaxLength_h) || !target_ok(T_C)) return false;
        const double t_s = t_h * 3600;
        if (t_s < end_s_ || n_ == kMaxPieces) return false;
        if (n_ == 0) add({0, T_C, 0});
        if (t_s > end_s_) {
            Piece& last = pieces_[n_ - 1];
            last.rate_C_per_h = (T_C - last.T_C) / (t_s - last.start_s) * 3600;
            add({t_s, T_C, 0});
            end_s_ = t_s;
        } else {
            pieces_[n_ - 1].T_C = T_C;
        }
        return true;
    }

    // Or piece by piece, to make the same recipe again from what operator[] gave. The last piece is
    // the final hold.
    bool piece(const Piece& p) {
        const bool in_order = n_ == 0 ? p.start_s == 0
                                      : p.start_s >= end_s_ && p.start_s <= kMaxLength_h * 3600;
        if (!in_order || !target_ok(p.T_C) || !std::isfinite(p.rate_C_per_h)) return false;
        if (n_ == kMaxPieces) return false;
        add(p);
        end_s_ = p.start_s;
        return true;
    }

    // --- Use it ---

    bool empty() const { return n_ == 0; }
    bool is_constant() const { return n_ == 1; }
    // When the last segment ends. The final target holds after that.
    double end_s() const { return end_s_; }
    int size() const { return n_; }
    const Piece& operator[](int i) const { return pieces_[i]; }

    double target_C(double t_s) const {
        const Piece& p = piece_at(t_s);
        return p.T_C + p.rate_C_per_h * std::fmax(t_s - p.start_s, 0) / 3600;
    }
    double rate_C_per_h(double t_s) const {
        return t_s < pieces_[0].start_s ? 0 : piece_at(t_s).rate_C_per_h;
    }

    // The first time from t_s on at which the target is at or below T_C, or -1 if there is none.
    double time_at_or_below(double T_C, double t_s) const {
        for (int i = 0; i < n_; ++i) {
            const bool last = i + 1 == n_;
            if (!last && pieces_[i + 1].start_s <= t_s) continue;  // over
            const Piece& p = pieces_[i];
            const double from_s = std::fmax(t_s, p.start_s);
            const double from_C = p.T_C + p.rate_C_per_h * (from_s - p.start_s) / 3600;
            if (from_C <= T_C) return from_s;
            if (last || p.rate_C_per_h >= 0) continue;
            const double there_s = from_s + (T_C - from_C) / p.rate_C_per_h * 3600;
            if (there_s < pieces_[i + 1].start_s) return there_s;
        }
        return -1;
    }

private:
    // The last piece always holds the final target, from end_s_ on.
    void add(const Piece& piece) { pieces_[n_++] = piece; }

    // The final target.
    double last_C() const { return pieces_[n_ - 1].T_C; }

    bool segment(const Piece& piece, double hours, double to_C) {
        const double end_s = end_s_ + hours * 3600;
        if (!(hours >= 0 && end_s <= kMaxLength_h * 3600) || n_ == kMaxPieces) return false;
        if (n_ > 0) --n_;  // takes the place of the final hold
        add(piece);
        add({end_s, to_C, 0});
        end_s_ = end_s;
        return true;
    }

    // If several pieces start together, the last one wins.
    const Piece& piece_at(double t_s) const {
        int i = n_ - 1;
        while (i > 0 && pieces_[i].start_s > t_s) --i;
        return pieces_[i];
    }

    Piece pieces_[kMaxPieces]{};
    int n_ = 0;
    double end_s_ = 0;
};

}  // namespace bath
