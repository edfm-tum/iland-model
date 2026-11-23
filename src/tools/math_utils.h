#ifndef MATH_UTILS_H
#define MATH_UTILS_H

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
// #include <array>


// 1. Define the available modes
enum class ExpMode {
    Std,        // std::exp (Slow, Exact)
    BitHack,     // Schraudolph (Fastest, ~3.5% error)
    Hybrid       // Centered range reduction + 5th-order Horner (Fast, <2.5e-6 max error, <1e-9 near 0)
};

/* test-results with i7 laptop:

BitHack:  "865.396ms" --> errors between 0 and 5%
Hybrid:   "882.159ms" --> centered reduction + 5th-order Horner: <2.5e-6 worst-case rel. error, <1e-9 for |x|<=0.1
standard: "9774.81ms"
*/

// 2. CONFIGURATION: Change this single line to switch implementations
constexpr ExpMode CurrentExpMode = ExpMode::Hybrid;

// 3. The Implementation Details (Private/Internal)
namespace detailed {

inline double exp_bithack(double x) {
    if (x < -80.0) return 0.0;
    constexpr double a = (1LL << 52) / 0.69314718056;
    constexpr double b = (1LL << 52) * (1023.0 - 0.0);
    uint64_t val = static_cast<uint64_t>(a * x + b);
    double res;
    std::memcpy(&res, &val, sizeof(double));
    return res;
}
// Constants for ln(2)
constexpr double LN2 = 0.6931471805599453;
constexpr double INV_LN2 = 1.4426950408889634;

inline double exp_hybrid(double x) {
    // Fast exponential approximation using centered range reduction x = n*ln(2) + r,
    // with r in [-ln(2)/2, +ln(2)/2] and a 5th-order Horner polynomial for e^r.
    // Max relative error: < 2.5e-6 over the full double range, < 1e-9 for |x| <= 0.1,
    // exact 1.0 at x = 0.0.

    if (x != x) return x;                                          // NaN
    if (x < -708.0) return 0.0;                                    // underflow & -Inf
    if (x > 709.0) return std::numeric_limits<double>::infinity(); // overflow & +Inf

    // Centered range reduction: n = round(x / ln(2)), r in [-ln(2)/2, +ln(2)/2]
    int64_t ni = static_cast<int64_t>(x * INV_LN2 + (x >= 0.0 ? 0.5 : -0.5));
    double r = x - static_cast<double>(ni) * LN2;

    // Exact 2^n via IEEE-754 exponent bits (1023 + ni is guaranteed in [2, 2046])
    uint64_t n_bits = static_cast<uint64_t>(1023 + ni) << 52;
    double pow2n;
    std::memcpy(&pow2n, &n_bits, sizeof(double));

    // 5th-order Horner polynomial for e^r: 1 + r + r^2/2 + r^3/6 + r^4/24 + r^5/120
    constexpr double c2 = 0.5;
    constexpr double c3 = 1.0 / 6.0;
    constexpr double c4 = 1.0 / 24.0;
    constexpr double c5 = 1.0 / 120.0;
    double r_poly = 1.0 + r * (1.0 + r * (c2 + r * (c3 + r * (c4 + r * c5))));

    return pow2n * r_poly;
}
}

// 4. The Public Interface
// The compiler generates code ONLY for the selected branch.
inline double model_exp(double x) {
    if constexpr (CurrentExpMode == ExpMode::Std) {
        return std::exp(x);
    }
    else if constexpr (CurrentExpMode == ExpMode::BitHack) {
        return detailed::exp_bithack(x);
    }
    else if constexpr (CurrentExpMode == ExpMode::Hybrid) {
        return detailed::exp_hybrid(x);
    }
}

#endif // MATH_UTILS_H
