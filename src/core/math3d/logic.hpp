#ifndef SATURN_CORE_MATH3D_LOGIC_HPP
#define SATURN_CORE_MATH3D_LOGIC_HPP

/* Pure, host-testable 3D math for libsaturn.
 *
 * Shared geometry/physics numerical helpers live below graphics; ordinary
 * host builds use only inline C++ and do not require scene initialization.
 * The SH-2 divider optimization is conditionally compiled for Saturn.
 * The public C API in include/saturn/math3d.h is a thin wrapper over these
 * helpers.
 *
 * All values are 16.16 fixed point (sat_fx16_t). Angles are degrees. Matrices
 * are 4x4 row-major: element (row, col) lives at m[row * 4 + col].
 */

#include <stdint.h>

#include "saturn/core.h"
#include "saturn/math3d.h"
#include "src/core/math_trig.hpp"

namespace saturn::core::math3d {

/* ------------------------------------------------------------------ */
/* Scalar helpers                                                      */
/* ------------------------------------------------------------------ */

static inline sat_fx16_t fx_mul(sat_fx16_t a, sat_fx16_t b) {
    return sat_fx16_mul(a, b);
}

inline sat_fx16_t fx_from_int(int32_t v) {
    return static_cast<sat_fx16_t>(v << 16);
}

inline int32_t fx_to_int(sat_fx16_t v) {
    return static_cast<int32_t>(v >> 16);
}

inline sat_fx16_t fx_abs(sat_fx16_t v) {
    return (v < 0) ? static_cast<sat_fx16_t>(-v) : v;
}

/* SH7604 DIVU register addresses, shared by synchronous and overlapped math. */
constexpr uintptr_t kDivuDivisorAddress = SAT_DETAIL_DIVU_DIVISOR;
constexpr uintptr_t kDivuControlAddress = SAT_DETAIL_DIVU_CONTROL;
constexpr uintptr_t kDivuDividendHighAddress = SAT_DETAIL_DIVU_HIGH;
constexpr uintptr_t kDivuDividendLowQuotientAddress = SAT_DETAIL_DIVU_LOW;

inline void divu_start(int64_t num, int32_t den) {
#if defined(__sh__)
    sat_detail_divu_start(static_cast<uint32_t>(static_cast<uint64_t>(num) >> 32u),
                          static_cast<uint32_t>(num), den);
#else
    (void)num;
    (void)den;
#endif
}

inline int32_t divu_finish(int64_t num, int32_t den) {
#if defined(__sh__)
    (void)num;
    (void)den;
    return sat_detail_divu_quotient();
#else
    return static_cast<int32_t>(num / den);
#endif
}

/* Signed 64/32 division truncating toward zero, for a quotient the caller
 * guarantees fits in 32 bits.
 *
 * On the SH-2 this runs on the on-chip division unit -- a fixed 39-cycle
 * hardware divide -- instead of libgcc's __divdi3, a bit-serial software loop
 * that projection and pose decoding used to call thousands of times a frame.
 * The registers are dereferenced here, never bound to a global, to avoid
 * static initialization side effects. The host build keeps
 * the plain operator, which has identical semantics. */
inline int32_t div_s64_s32(int64_t num, int32_t den) {
    divu_start(num, den);
    return divu_finish(num, den);
}

/* n / d for any int64 operands with d != 0, exactly as C. On the SH-2, a
 * divisor that fits 32 bits with a quotient of magnitude at most
 * INT32_MAX - 1 (no divider overflow, SH7604 10.3.3) goes to the divider; the
 * bound is one 32x32 product. Anything wider keeps __divdi3. */
inline int64_t div_s64_fast(int64_t n, int64_t d) {
#if defined(__sh__)
    if (d != 0 && d >= -INT32_MAX && d <= INT32_MAX) {
        const uint32_t mag_den = d < 0 ? static_cast<uint32_t>(-d) : static_cast<uint32_t>(d);
        const uint64_t mag_num = n < 0 ? 0u - static_cast<uint64_t>(n) : static_cast<uint64_t>(n);
        if (mag_num <= static_cast<uint64_t>(static_cast<uint32_t>(INT32_MAX - 1)) * mag_den)
            return div_s64_s32(n, static_cast<int32_t>(d));
    }
#endif
    return n / d;
}

static inline sat_fx16_t fx_div(sat_fx16_t a, sat_fx16_t b) {
    return sat_fx16_div(a, b);
}

/* Restoring integer square root. Start at a power of four at least as
 * large as the highest power of four in x, then skip empty bit pairs. */
constexpr uint32_t isqrt32(uint32_t x, uint32_t bit = 1u << 30) {
    uint32_t root = 0;
    while (bit > x) bit >>= 2;
    while (bit != 0) {
        if (x >= root + bit) {
            x -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

/* The high half of floor(sqrt(x)) is floor(sqrt(x >> 32)). Complete
 * the low half with 32x32 -> 64 products (DMULU.L on the SH-2). */
inline __attribute__((cold, noinline)) uint32_t isqrt64(uint64_t x) {
    const uint32_t high = static_cast<uint32_t>(x >> 32);
    if (high == 0) return isqrt32(static_cast<uint32_t>(x));

    uint32_t root = isqrt32(high, high < 0x10000u ? 1u << 14 : 1u << 30) << 16;
    for (uint32_t bit = 1u << 15; bit != 0; bit >>= 1) {
        const uint32_t candidate = root | bit;
        if (static_cast<uint64_t>(candidate) * candidate <= x) root = candidate;
    }
    return root;
}

/* Interpolate the root of a 32-bit unsigned mantissa in [2^30, 2^32).
 * Each word packs a rounded endpoint in the high half and the increment
 * to the next endpoint in the low half. The result has eight extra bits. */
struct RootSeeds {
    uint32_t values[192]{};

    static constexpr uint32_t endpoint(uint32_t i) {
        if (i == 256) return 65536;
        const uint32_t x = i << 24;
        const uint32_t floor = isqrt32(x);
        return floor + (x > floor * (floor + 1));
    }

    constexpr RootSeeds() {
        for (uint32_t i = 64; i < 256; ++i) {
            const uint32_t start = endpoint(i);
            values[i - 64] = (start << 16) | (endpoint(i + 1) - start);
        }
    }
};
inline constexpr RootSeeds kRootSeeds{};

/* Normalize in pairs of bits. Track the inverse shift as a multiplier
 * so the SH-2 can rescale with DMULU.L instead of a variable shift. */
inline uint32_t root_seed(uint32_t& mantissa, uint32_t& scale) {
    if (mantissa < (1u << 16)) { mantissa <<= 16; scale >>= 8; }
    if (mantissa < (1u << 24)) { mantissa <<= 8; scale >>= 4; }
    if (mantissa < (1u << 28)) { mantissa <<= 4; scale >>= 2; }
    if (mantissa < (1u << 30)) { mantissa <<= 2; scale >>= 1; }

    const uint32_t pair = kRootSeeds.values[(mantissa >> 24) - 64];
    const uint32_t fraction = (mantissa >> 16) & 255u;
    return ((pair >> 16) << 8) + (pair & 65535u) * fraction;
}

/* Integer Newton gives floor((seed + n / seed) / 2), an upper bound
 * on floor(sqrt(n)). Check the candidate against the full radicand. */
inline uint32_t root_step(uint64_t n, uint32_t seed) {
    return (seed + div_s64_s32(static_cast<int64_t>(n), seed)) >> 1;
}

inline uint32_t isqrt64_divu(uint64_t n) {
    uint32_t leading = static_cast<uint32_t>(n >> 32);
    if (leading >= 0x30000000u) return isqrt64(n);

    // The seed is scaled by 256. Restore the dropped bits under the
    // square root and cancel that factor in the same product.
    uint32_t scale = 1u << 24;
    if (leading < 64) {
        leading = static_cast<uint32_t>(n >> 16);
        if (leading < 64) return isqrt64(n);
        scale = 1u << 16;
    }
    const uint32_t estimate = root_seed(leading, scale);
    const uint32_t seed = (static_cast<uint64_t>(estimate) * scale) >> 16;
    uint32_t root = root_step(n, seed);
    if (static_cast<uint64_t>(root) * root > n) {
        --root;
        // The largest vectors can need more than one correction.
        while (static_cast<uint64_t>(root) * root > n) --root;
    }
    return root;
}

/* Length of a 16.16 vector, computed without ever forming a 16.16 product.
 *
 * The obvious fx_sqrt(fx_mul(x,x) + fx_mul(y,y) + fx_mul(z,z)) overflows
 * int32 once any component passes about 181.0, because fx_mul reduces by
 * 2^16 but the square itself does not fit first. A camera 260 units above a
 * board is past that, and the result is not a slightly wrong length but a
 * sign-flipped one, which turns the whole view matrix into nonsense.
 *
 * Squaring in int64 keeps the sum at the 2^32 scale, so its integer square
 * root is already the 16.16 answer. */
inline uint64_t length_squared(sat_fx16_t x, sat_fx16_t y, sat_fx16_t z) {
    return static_cast<uint64_t>(static_cast<int64_t>(x) * x) +
           static_cast<uint64_t>(static_cast<int64_t>(y) * y) +
           static_cast<uint64_t>(static_cast<int64_t>(z) * z);
}

inline sat_fx16_t fx_len3(sat_fx16_t x, sat_fx16_t y, sat_fx16_t z) {
    const uint32_t root = isqrt64_divu(length_squared(x, y, z));
    return root > INT32_MAX ? INT32_MAX : static_cast<sat_fx16_t>(root);
}

/* The Q16.16 result is floor(sqrt(v << 16)). The shift can require
 * 47 bits, even though the input and result both fit in 32 bits. */
inline sat_fx16_t fx_sqrt(sat_fx16_t v) {
    if (v <= 0) {
        return 0;
    }
    uint32_t mantissa = static_cast<uint32_t>(v);
    uint32_t scale = 1u << 16;
    const uint32_t seed = root_seed(mantissa, scale);
    const uint64_t n = static_cast<uint64_t>(mantissa) << 16;
    // In this window the interpolation error is at most 2.5 units
    // before scaling by 256 (1 for curvature, 1 for the discarded
    // fraction, 0.5 for rounding). Newton's error is at most
    // 640^2 / (2 * seed) < 1, so one decrement suffices.
    const uint32_t root = root_step(n, seed);
    const uint32_t corrected = root - (static_cast<uint64_t>(root) * root > n);
    return (static_cast<uint64_t>(corrected) * scale) >> 16;
}

/* ------------------------------------------------------------------ */
/* Vector helpers                                                      */
/* ------------------------------------------------------------------ */

inline sat_vec3_t vec3(sat_fx16_t x, sat_fx16_t y, sat_fx16_t z) {
    sat_vec3_t v;
    v.x = x;
    v.y = y;
    v.z = z;
    return v;
}

inline sat_vec3_t vec3_add(const sat_vec3_t& a, const sat_vec3_t& b) {
    return vec3(a.x + b.x, a.y + b.y, a.z + b.z);
}

inline sat_vec3_t vec3_sub(const sat_vec3_t& a, const sat_vec3_t& b) {
    return vec3(a.x - b.x, a.y - b.y, a.z - b.z);
}

inline sat_vec3_t vec3_scale(const sat_vec3_t& a, sat_fx16_t s) {
    return vec3(fx_mul(a.x, s), fx_mul(a.y, s), fx_mul(a.z, s));
}

static inline sat_fx16_t vec3_dot(const sat_vec3_t& a, const sat_vec3_t& b) {
    return sat_vec3_dot(&a, &b);
}

inline sat_vec3_t vec3_cross(const sat_vec3_t& a, const sat_vec3_t& b) {
    return vec3(
        static_cast<sat_fx16_t>(fx_mul(a.y, b.z) - fx_mul(a.z, b.y)),
        static_cast<sat_fx16_t>(fx_mul(a.z, b.x) - fx_mul(a.x, b.z)),
        static_cast<sat_fx16_t>(fx_mul(a.x, b.y) - fx_mul(a.y, b.x)));
}

inline sat_fx16_t vec3_length(const sat_vec3_t& v) {
    return fx_len3(v.x, v.y, v.z);
}

/* Constant shifts let the SH-2 extract the rounded result directly. */
struct Normalization {
    int32_t reciprocal;
    bool small;

    sat_fx16_t operator()(sat_fx16_t value) const {
        const int64_t product = static_cast<int64_t>(value) * reciprocal;
        return small ? static_cast<sat_fx16_t>((product + (1 << 13)) >> 14)
                     : static_cast<sat_fx16_t>((product + (1 << 29)) >> 30);
    }
};

inline Normalization normalization_factor(uint64_t sum) {
    /* Keep the reciprocal within the signed DIVU range. For tiny vectors
     * retain 16 extra bits in the root so even {1, 1, 0} has a useful
     * direction. For lengths above INT32_MAX halve both DIVU operands. */
    /* A raw length of 32768 would give 2^31, one past INT32_MAX. */
    const bool small = sum < uint64_t{32769} * 32769;
    const uint32_t len = isqrt64_divu(small ? sum << 32 : sum);
    const bool wide = len > INT32_MAX;
    const int32_t divisor = static_cast<int32_t>(wide ? len >> 1 : len);
    const int64_t numerator = wide ? int64_t{1} << 45 : int64_t{1} << 46;
    return {div_s64_s32(numerator + divisor / 2, divisor), small};
}

inline sat_vec3_t vec3_normalize(const sat_vec3_t& v) {
    const uint64_t sum = length_squared(v.x, v.y, v.z);
    if (sum == 0) return vec3(0, 0, 0);
    const auto scale = normalization_factor(sum);
    return {scale(v.x), scale(v.y), scale(v.z)};
}

/* Quaternion rotations. The only four-component sum that wraps uint64_t
 * is four INT32_MIN values, whose normalized components are all -0.5. */
inline uint64_t quat_length_squared(const sat_quat_t& q) {
    return length_squared(q.x, q.y, q.z) + static_cast<uint64_t>(static_cast<int64_t>(q.w) * q.w);
}

inline bool quat_unit(const sat_quat_t& q) {
    constexpr uint64_t one = uint64_t{1} << 32;
    const uint64_t sum = quat_length_squared(q);
    return sum >= one - one / 128 && sum <= one + one / 128;
}

inline sat_quat_t quat_normalize(const sat_quat_t& q) {
    const uint64_t sum = quat_length_squared(q);
    if (!sum) {
        if (q.x == INT32_MIN) return {-32768, -32768, -32768, -32768};
        return {0, 0, 0, SAT_FX16_ONE};
    }
    const auto scale = normalization_factor(sum);
    return {scale(q.x), scale(q.y), scale(q.z), scale(q.w)};
}

inline sat_quat_t quat_conjugate(const sat_quat_t& q) {
    return {-q.x, -q.y, -q.z, q.w};
}

inline int64_t quat_dot(const sat_quat_t& a, const sat_quat_t& b) {
    return static_cast<int64_t>(a.x) * b.x + static_cast<int64_t>(a.y) * b.y +
           static_cast<int64_t>(a.z) * b.z + static_cast<int64_t>(a.w) * b.w;
}

inline sat_quat_t quat_multiply(const sat_quat_t& a, const sat_quat_t& b) {
    const int64_t x = a.x, y = a.y, z = a.z, w = a.w;
    const auto round = [](int64_t v) { return static_cast<sat_fx16_t>((v + 32768) >> 16); };
    return {round(w * b.x + x * b.w + y * b.z - z * b.y),
            round(w * b.y - x * b.z + y * b.w + z * b.x),
            round(w * b.z + x * b.y - y * b.x + z * b.w),
            round(w * b.w - x * b.x - y * b.y - z * b.z)};
}

/* Round each doubled pair of Q32 products once, after addition or subtraction. */
inline void quat_rows(sat_fx16_t* m, const sat_quat_t& q, const sat_vec3_t* translation) {
    const int64_t x = q.x, y = q.y, z = q.z, w = q.w;
    const int64_t xx = x * x, yy = y * y, zz = z * z;
    const int64_t xy = x * y, xz = x * z, yz = y * z;
    const int64_t wx = w * x, wy = w * y, wz = w * z;
    const auto twice = [](int64_t v) { return static_cast<sat_fx16_t>((v + 16384) >> 15); };
    m[0] = SAT_FX16_ONE - twice(yy + zz);
    m[1] = twice(xy - wz);
    m[2] = twice(xz + wy);
    m[3] = translation ? translation->x : 0;
    m[4] = twice(xy + wz);
    m[5] = SAT_FX16_ONE - twice(xx + zz);
    m[6] = twice(yz - wx);
    m[7] = translation ? translation->y : 0;
    m[8] = twice(xz - wy);
    m[9] = twice(yz + wx);
    m[10] = SAT_FX16_ONE - twice(xx + yy);
    m[11] = translation ? translation->z : 0;
}

inline bool quat_rotate_vec3(sat_vec3_t& out, const sat_quat_t& q, const sat_vec3_t& v) {
    sat_affine3_t rotation;
    quat_rows(rotation.m, q, nullptr);
    const auto component = [&](int row) {
        return (static_cast<int64_t>(rotation.m[row]) * v.x +
                static_cast<int64_t>(rotation.m[row + 1]) * v.y +
                static_cast<int64_t>(rotation.m[row + 2]) * v.z) >> 16;
    };
    const int64_t x = component(0), y = component(4), z = component(8);
    if (x < INT32_MIN || x > INT32_MAX || y < INT32_MIN || y > INT32_MAX ||
        z < INT32_MIN || z > INT32_MAX) return false;
    out = {static_cast<sat_fx16_t>(x), static_cast<sat_fx16_t>(y), static_cast<sat_fx16_t>(z)};
    return true;
}

/* Cross product that keeps its direction for edges of any length a scene is
 * likely to contain, WITHOUT normalising.
 *
 * vec3_cross reduces each product by 2^16 as it goes, so crossing two edges a
 * couple of hundred units long overflows int32 and yields a normal pointing
 * somewhere arbitrary -- which shows up as a large polygon being culled or
 * lit backwards while every small one behaves. Keeping the full 64-bit
 * products and scaling them down until they fit fixes that.
 *
 * The length is meaningless; only the direction is. That is deliberate:
 * normalising costs a square root, a divide and three multiplies, and the two
 * things face normals are used for -- the sign of a dot product, and a dot
 * divided by the length -- do not need it. */
inline sat_vec3_t vec3_cross_scaled(const sat_vec3_t& a, const sat_vec3_t& b) {
    int64_t cx = (static_cast<int64_t>(a.y) * b.z) - (static_cast<int64_t>(a.z) * b.y);
    int64_t cy = (static_cast<int64_t>(a.z) * b.x) - (static_cast<int64_t>(a.x) * b.z);
    int64_t cz = (static_cast<int64_t>(a.x) * b.y) - (static_cast<int64_t>(a.y) * b.x);
    int64_t m = (cx < 0) ? -cx : cx;
    const int64_t ay = (cy < 0) ? -cy : cy;
    const int64_t az = (cz < 0) ? -cz : cz;
    if (ay > m) { m = ay; }
    if (az > m) { m = az; }
    if (m == 0) {
        return vec3(0, 0, 0);
    }
    /* Preserve the original shift sequence, narrowing only after every
     * component fits int32_t. Negative arithmetic rounding can make a
     * component's magnitude m+1, which still fits when m <= INT32_MAX.
     * SH-2 can then use one SHAR per component instead of 64-bit shifts. */
    while (m > INT32_MAX) {
        cx >>= 1;
        cy >>= 1;
        cz >>= 1;
        m >>= 1;
    }
    int32_t x = static_cast<int32_t>(cx);
    int32_t y = static_cast<int32_t>(cy);
    int32_t z = static_cast<int32_t>(cz);
    uint32_t maximum = static_cast<uint32_t>(m);
    constexpr uint32_t scaled_normal_limit = 1u << 20;
    /* 2^20 leaves room for the squares fx_len3 takes without overflow. */
    while (maximum > scaled_normal_limit) {
        x >>= 1;
        y >>= 1;
        z >>= 1;
        maximum >>= 1;
    }
    return vec3(x, y, z);
}

/* Unit-length cross product. Only call this where the length actually
 * matters; see the note above. */
inline sat_vec3_t vec3_cross_unit(const sat_vec3_t& a, const sat_vec3_t& b) {
    return vec3_normalize(vec3_cross_scaled(a, b));
}

inline int64_t vec3_dot_raw(const sat_vec3_t& a, const sat_vec3_t& b) {
    return (static_cast<int64_t>(a.x) * static_cast<int64_t>(b.x)) +
           (static_cast<int64_t>(a.y) * static_cast<int64_t>(b.y)) +
           (static_cast<int64_t>(a.z) * static_cast<int64_t>(b.z));
}

/* ------------------------------------------------------------------ */
/* Trigonometry (degrees)                                            */
/* ------------------------------------------------------------------ */

inline sat_fx16_t sin_deg_fx(sat_fx16_t degrees) {
    return trig::sin16(trig::angle_from_degrees(degrees));
}

inline sat_fx16_t cos_deg_fx(sat_fx16_t degrees) {
    return trig::cos16(trig::angle_from_degrees(degrees));
}

inline void sincos_deg_fx(sat_fx16_t degrees, sat_fx16_t* sine, sat_fx16_t* cosine) {
    trig::sincos16(trig::angle_from_degrees(degrees), sine, cosine);
}

inline sat_fx16_t tan_deg_fx(sat_fx16_t degrees) {
    sat_fx16_t s, c;
    sincos_deg_fx(degrees, &s, &c);
    return c == 0 ? 0 : fx_div(s, c);
}

/* ------------------------------------------------------------------ */
/* Matrix helpers                                                      */
/* ------------------------------------------------------------------ */

static_assert(sizeof(sat_affine3_t) == 48);

inline bool is_affine(const sat_fx16_t* m) {
    return m[12] == 0 && m[13] == 0 && m[14] == 0 && m[15] == SAT_FX16_ONE;
}

inline void set_affine_row(sat_fx16_t* m) {
    m[12] = m[13] = m[14] = 0;
    m[15] = SAT_FX16_ONE;
}

inline void affine_identity(sat_fx16_t* m) {
    for (int i = 0; i < 12; ++i) m[i] = 0;
    m[0] = m[5] = m[10] = SAT_FX16_ONE;
}

inline void mat4_identity(sat_fx16_t* m) {
    affine_identity(m);
    set_affine_row(m);
}

#if defined(__sh__)
extern "C" void sat_affine_compose_sh2(
    sat_fx16_t* out, const sat_fx16_t* a, const sat_fx16_t* b);
#endif

/* Both layouts share their first three rows. The leaf writes only those
 * rows and needs disjoint output. Accumulate modulo 2^64 so even a sum
 * outside signed int64 has the same bits 16..47 as the SH-2 accumulator. */
inline void affine_product(sat_fx16_t* out, const sat_fx16_t* a, const sat_fx16_t* b) {
#if defined(__sh__)
    sat_affine_compose_sh2(out, a, b);
#else
    for (int row = 0; row < 3; ++row) {
        const sat_fx16_t* lhs = a + row * 4;
        for (int col = 0; col < 4; ++col) {
            uint64_t sum = 0;
            for (int k = 0; k < 3; ++k) {
                const int64_t product = static_cast<int64_t>(lhs[k]) * b[k * 4 + col];
                sum += static_cast<uint64_t>(product);
            }
            uint32_t result = static_cast<uint32_t>(sum >> 16);
            if (col == 3) result += static_cast<uint32_t>(lhs[3]);
            out[row * 4 + col] = static_cast<sat_fx16_t>(result);
        }
    }
#endif
}

inline void affine_multiply(sat_fx16_t* out, const sat_fx16_t* a, const sat_fx16_t* b) {
    if (out != a && out != b) {
        affine_product(out, a, b);
        return;
    }
    sat_affine3_t tmp;
    affine_product(tmp.m, a, b);
    for (int i = 0; i < 12; ++i) out[i] = tmp.m[i];
}

inline void mat4_multiply(sat_fx16_t* out, const sat_fx16_t* a, const sat_fx16_t* b) {
    if (is_affine(a) && is_affine(b)) {
        affine_multiply(out, a, b);
        set_affine_row(out);
        return;
    }
    sat_fx16_t tmp[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            sat_fx16_t acc = 0;
            for (int k = 0; k < 4; ++k) {
                acc = static_cast<sat_fx16_t>(
                    acc + fx_mul(a[row * 4 + k], b[k * 4 + col]));
            }
            tmp[row * 4 + col] = acc;
        }
    }
    for (int i = 0; i < 16; ++i) {
        out[i] = tmp[i];
    }
}

inline void mat4_translate(sat_fx16_t* m, sat_fx16_t tx, sat_fx16_t ty, sat_fx16_t tz) {
    mat4_identity(m);
    m[3] = tx;
    m[7] = ty;
    m[11] = tz;
}

inline void mat4_scale(sat_fx16_t* m, sat_fx16_t sx, sat_fx16_t sy, sat_fx16_t sz) {
    mat4_identity(m);
    m[0] = sx;
    m[5] = sy;
    m[10] = sz;
}

inline void mat4_rotate_x(sat_fx16_t* m, sat_fx16_t degrees) {
    sat_fx16_t s, c;
    sincos_deg_fx(degrees, &s, &c);
    mat4_identity(m);
    m[5] = c;
    m[6] = static_cast<sat_fx16_t>(-s);
    m[9] = s;
    m[10] = c;
}

inline void mat4_rotate_y(sat_fx16_t* m, sat_fx16_t degrees) {
    sat_fx16_t s, c;
    sincos_deg_fx(degrees, &s, &c);
    mat4_identity(m);
    m[0] = c;
    m[2] = s;
    m[8] = static_cast<sat_fx16_t>(-s);
    m[10] = c;
}

inline void mat4_rotate_z(sat_fx16_t* m, sat_fx16_t degrees) {
    sat_fx16_t s, c;
    sincos_deg_fx(degrees, &s, &c);
    mat4_identity(m);
    m[0] = c;
    m[1] = static_cast<sat_fx16_t>(-s);
    m[4] = s;
    m[5] = c;
}

/* Right-handed look-at, matching the standard OpenGL convention:
 *   f = normalize(center - eye), s = normalize(f x up), u = s x f
 * The view matrix maps world space into camera space with the camera looking
 * down -Z. */
inline sat_result_t mat4_reflection(sat_fx16_t* out, const sat_vec3_t& point,
                                    const sat_vec3_t& normal) {
    const sat_fx16_t n[] = {normal.x, normal.y, normal.z};
    for (const sat_fx16_t component : n) {
        if (component < -SAT_FX16_ONE - 4 || component > SAT_FX16_ONE + 4)
            return SAT_ERR_INVALID_ARG;
    }
    if (fx_abs(vec3_length(normal) - SAT_FX16_ONE) > 4)
        return SAT_ERR_INVALID_ARG;

    // Reflect p as p - 2n(n·p) + 2n(n·point). Keep the offset wide
    // until the final shift so a distant plane cannot wrap the translation.
    const int64_t offset = static_cast<int64_t>(normal.x) * point.x
                         + static_cast<int64_t>(normal.y) * point.y
                         + static_cast<int64_t>(normal.z) * point.z;
    sat_fx16_t matrix[16];
    mat4_identity(matrix);
    for (int row = 0; row < 3; ++row) {
        const int64_t translation = (offset * n[row]) >> 31;
        if (translation < INT32_MIN || translation > INT32_MAX)
            return SAT_ERR_INVALID_ARG;
        matrix[row * 4 + 3] = static_cast<sat_fx16_t>(translation);
        for (int col = 0; col < 3; ++col)
            matrix[row * 4 + col] -= fx_mul(2 * n[row], n[col]);
    }
    for (int i = 0; i < 16; ++i) out[i] = matrix[i];
    return SAT_OK;
}

inline void mat4_look_at(
    sat_fx16_t* m,
    sat_fx16_t ex, sat_fx16_t ey, sat_fx16_t ez,
    sat_fx16_t cx, sat_fx16_t cy, sat_fx16_t cz,
    sat_fx16_t ux, sat_fx16_t uy, sat_fx16_t uz
) {
    const sat_vec3_t f = vec3_normalize(vec3(cx - ex, cy - ey, cz - ez));
    const sat_vec3_t s = vec3_normalize(vec3_cross(f, vec3(ux, uy, uz)));
    const sat_fx16_t fx = f.x, fy = f.y, fz = f.z;
    const sat_fx16_t sx = s.x, sy = s.y, sz = s.z;

    /* u = s x f */
    const sat_fx16_t ux2 = fx_mul(sy, fz) - fx_mul(sz, fy);
    const sat_fx16_t uy2 = fx_mul(sz, fx) - fx_mul(sx, fz);
    const sat_fx16_t uz2 = fx_mul(sx, fy) - fx_mul(sy, fx);

    m[0] = sx;  m[1] = sy;  m[2] = sz;  m[3] = -(fx_mul(sx, ex) + fx_mul(sy, ey) + fx_mul(sz, ez));
    m[4] = ux2; m[5] = uy2; m[6] = uz2; m[7] = -(fx_mul(ux2, ex) + fx_mul(uy2, ey) + fx_mul(uz2, ez));
    m[8] = -fx; m[9] = -fy; m[10] = -fz; m[11] = (fx_mul(fx, ex) + fx_mul(fy, ey) + fx_mul(fz, ez));
    m[12] = 0;  m[13] = 0;  m[14] = 0;  m[15] = SAT_FX16_ONE;
}

/* Perspective projection. fov_y is in degrees, aspect = width/height, near/far
 * in world units. Result maps view space to OpenGL-style clip space. */
inline sat_result_t mat4_perspective(
    sat_fx16_t* m,
    sat_fx16_t fov_y,
    sat_fx16_t aspect,
    sat_fx16_t near_z,
    sat_fx16_t far_z
) {
    if (aspect <= 0 || near_z <= 0 || far_z <= near_z) {
        return SAT_ERR_INVALID_ARG;
    }
    const sat_fx16_t half = static_cast<sat_fx16_t>(fov_y >> 1);
    const sat_fx16_t t = tan_deg_fx(half);
    if (t == 0) {
        return SAT_ERR_INVALID_ARG;
    }
    const sat_fx16_t f = fx_div(SAT_FX16_ONE, t);

    for (int i = 0; i < 16; ++i) {
        m[i] = 0;
    }
    m[0] = fx_div(f, aspect);
    m[5] = f;
    m[10] = fx_div(static_cast<sat_fx16_t>(far_z + near_z), static_cast<sat_fx16_t>(near_z - far_z));
    m[11] = fx_div(static_cast<sat_fx16_t>(2 * fx_mul(far_z, near_z)),
                   static_cast<sat_fx16_t>(near_z - far_z));
    m[14] = static_cast<sat_fx16_t>(-SAT_FX16_ONE);
    m[15] = 0;
    return SAT_OK;
}

inline sat_vec4_t mat4_transform_vec4(const sat_fx16_t* m, sat_fx16_t x, sat_fx16_t y, sat_fx16_t z, sat_fx16_t w) {
    sat_vec4_t out = {};
    out.x = static_cast<sat_fx16_t>(
        fx_mul(m[0], x) + fx_mul(m[1], y) + fx_mul(m[2], z) + fx_mul(m[3], w));
    out.y = static_cast<sat_fx16_t>(
        fx_mul(m[4], x) + fx_mul(m[5], y) + fx_mul(m[6], z) + fx_mul(m[7], w));
    out.z = static_cast<sat_fx16_t>(
        fx_mul(m[8], x) + fx_mul(m[9], y) + fx_mul(m[10], z) + fx_mul(m[11], w));
    out.w = static_cast<sat_fx16_t>(
        fx_mul(m[12], x) + fx_mul(m[13], y) + fx_mul(m[14], z) + fx_mul(m[15], w));
    return out;
}

/* Projects a world point through a view-projection matrix to screen pixels.
 * screen_x/y use (0,0) top-left. Returns SAT_ERR_UNSUPPORTED when the point is
 * behind the camera (w <= 0), which callers must treat as "do not draw". */
inline sat_result_t project_to_screen(
    const sat_fx16_t* view_proj,
    sat_fx16_t x, sat_fx16_t y, sat_fx16_t z,
    int16_t screen_w,
    int16_t screen_h,
    int16_t* out_x,
    int16_t* out_y
) {
    if (out_x == nullptr || out_y == nullptr) {
        return SAT_ERR_INVALID_ARG;
    }
    const sat_vec4_t clip = mat4_transform_vec4(view_proj, x, y, z, SAT_FX16_ONE);
    if (clip.w <= 0) {
        return SAT_ERR_UNSUPPORTED;
    }
    const sat_fx16_t ndc_x = fx_div(clip.x, clip.w);
    const sat_fx16_t ndc_y = fx_div(clip.y, clip.w);
    const sat_fx16_t half_w = static_cast<sat_fx16_t>(static_cast<int32_t>(screen_w) << 15);
    const sat_fx16_t half_h = static_cast<sat_fx16_t>(static_cast<int32_t>(screen_h) << 15);
    *out_x = static_cast<int16_t>(fx_to_int(fx_mul(ndc_x + SAT_FX16_ONE, half_w)));
    *out_y = static_cast<int16_t>(fx_to_int(fx_mul(SAT_FX16_ONE - ndc_y, half_h)));
    return SAT_OK;
}

}  // namespace saturn::core::math3d

#endif /* SATURN_CORE_MATH3D_LOGIC_HPP */
