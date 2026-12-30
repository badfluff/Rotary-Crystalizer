// Decides whether firmware that came over Wi-Fi may stay.
#pragma once

namespace bath {

// New firmware is on trial. It is kept once everything has worked for 30 s without a break. If that
// doesn't happen within 5 minutes, the board goes back to the previous version. If it restarts for
// any reason before that, the chip goes back by itself.
class UpdateTrial {
public:
    static constexpr double kGood_s = 30;
    static constexpr double kLimit_s = 5 * 60;

    enum class Verdict { wait, keep, go_back };

    // `t_s`: seconds since the start.
    Verdict check(double t_s, bool works) {
        if (!works) {
            good_since_s_ = -1;
        } else if (good_since_s_ < 0) {
            good_since_s_ = t_s;
        } else if (t_s - good_since_s_ >= kGood_s) {
            return Verdict::keep;
        }
        return t_s >= kLimit_s ? Verdict::go_back : Verdict::wait;
    }

private:
    double good_since_s_ = -1;
};

}  // namespace bath
