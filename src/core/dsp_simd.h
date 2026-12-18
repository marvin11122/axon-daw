#pragma once
// AXON — SIMD-optimized DSP (SSE2 / SSE4.1 / AVX optional).
//
// All functions here are allocation-free, audio-thread-safe, and operate on
// stereo float buffers in chunks of 4 samples (SSE __m128). They fall back
// gracefully to scalar when the compiler target doesn't support intrinsics.

#include <algorithm>
#include <cmath>
#include <cstdint>

#if defined(__SSE__) || defined(__SSE2__) || defined(__x86_64__)
#  include <emmintrin.h>
#  define AXON_HAVE_SSE2 1
#endif
#if defined(__SSE4_1__)
#  include <smmintrin.h>
#  define AXON_HAVE_SSE41 1
#endif

namespace axon::simd {

// Four floats packed in one __m128: [x0, x1, x2, x3] = four consecutive samples
// of one channel (SOA style — L and R kept in separate registers for mixing).

inline __m128 load4(const float* p) {
#if AXON_HAVE_SSE2
    return _mm_loadu_ps(p);
#else
    return _mm_set_ps(p[3], p[2], p[1], p[0]);
#endif
}
inline void store4(float* p, __m128 v) {
#if AXON_HAVE_SSE2
    _mm_storeu_ps(p, v);
#else
    p[0] = v[0]; p[1] = v[1]; p[2] = v[2]; p[3] = v[3];
#endif
}
inline __m128 set4(float v) {
#if AXON_HAVE_SSE2
    return _mm_set1_ps(v);
#else
    return _mm_set_ps(v, v, v, v);
#endif
}
inline __m128 add4(__m128 a, __m128 b) {
#if AXON_HAVE_SSE2
    return _mm_add_ps(a, b);
#else
    __m128 r; r[0] = a[0] + b[0]; r[1] = a[1] + b[1]; r[2] = a[2] + b[2]; r[3] = a[3] + b[3]; return r;
#endif
}
inline __m128 sub4(__m128 a, __m128 b) {
#if AXON_HAVE_SSE2
    return _mm_sub_ps(a, b);
#else
    __m128 r; r[0] = a[0] - b[0]; r[1] = a[1] - b[1]; r[2] = a[2] - b[2]; r[3] = a[3] - b[3]; return r;
#endif
}
inline __m128 mul4(__m128 a, __m128 b) {
#if AXON_HAVE_SSE2
    return _mm_mul_ps(a, b);
#else
    __m128 r; r[0] = a[0] * b[0]; r[1] = a[1] * b[1]; r[2] = a[2] * b[2]; r[3] = a[3] * b[3]; return r;
#endif
}
inline __m128 mad4(__m128 a, __m128 b, __m128 c) { return add4(mul4(a, b), c); }
inline __m128 max4(__m128 a, __m128 b) {
#if AXON_HAVE_SSE41
    return _mm_max_ps(a, b);
#else
    __m128 r; r[0] = std::max(a[0], b[0]); r[1] = std::max(a[1], b[1]); r[2] = std::max(a[2], b[2]); r[3] = std::max(a[3], b[3]); return r;
#endif
}
inline __m128 abs4(__m128 v) {
#if AXON_HAVE_SSE41
    return _mm_andnot_ps(_mm_set1_ps(-0.0f), v);  // clear sign bit
#else
    __m128 r; r[0] = std::fabsf(v[0]); r[1] = std::fabsf(v[1]); r[2] = std::fabsf(v[2]); r[3] = std::fabsf(v[3]); return r;
#endif
}
inline float hsum4(__m128 v) {
#if AXON_HAVE_SSE2
    __m128 shuf = _mm_movehdup_ps(v);        // [x1, x1, x3, x3]
    __m128 sums = _mm_add_ps(v, shuf);       // [x0+x1, x1+x1, x2+x3, x3+x3]
    shuf = _mm_movehl_ps(shuf, sums);        // [x2+x3, x3+x3, ...]
    sums = _mm_add_ss(sums, shuf);           // scalar low = x0+x1+x2+x3
    return _mm_cvtss_f32(sums);
#else
    return v[0] + v[1] + v[2] + v[3];
#endif
}
inline float hmax4(__m128 v) {
#if AXON_HAVE_SSE2
    __m128 shuf = _mm_movehl_ps(v, v);
    v = _mm_max_ps(v, shuf);
    shuf = _mm_shuffle_ps(v, v, 0x1);
    v = _mm_max_ss(v, shuf);
    return _mm_cvtss_f32(v);
#else
    return std::max(std::max(v[0], v[1]), std::max(v[2], v[3]));
#endif
}

// Mix a mono source into stereo output with per-sample gain & equal-power pan.
//   outL[i] += src[i] * gain * cos((pan+1)/4 * pi)
//   outR[i] += src[i] * gain * sin((pan+1)/4 * pi)
inline void mixMonoToStereo(const float* src, float* outL, float* outR,
                            int n, float gain, float pan) {
    const float gl = gain * std::cos((pan + 1.0f) * 0.25f * 3.14159265358979323846f);
    const float gr = gain * std::sin((pan + 1.0f) * 0.25f * 3.14159265358979323846f);
    const __m128 gL = set4(gl), gR = set4(gr);
    int i = 0;
    for (; i + 3 < n; i += 4) {
        __m128 s = load4(src + i);
        __m128 l = load4(outL + i);
        __m128 r = load4(outR + i);
        l = add4(l, mul4(s, gL));
        r = add4(r, mul4(s, gR));
        store4(outL + i, l);
        store4(outR + i, r);
    }
    for (; i < n; ++i) {
        outL[i] += src[i] * gl;
        outR[i] += src[i] * gr;
    }
}

// Mix a stereo source into stereo output with gain.
inline void mixStereo(const float* inL, const float* inR, float* outL, float* outR,
                      int n, float gain) {
    const __m128 g = set4(gain);
    int i = 0;
    for (; i + 3 < n; i += 4) {
        __m128 l = load4(inL + i);
        __m128 r = load4(inR + i);
        __m128 ol = load4(outL + i);
        __m128 or_ = load4(outR + i);
        ol = add4(ol, mul4(l, g));
        or_ = add4(or_, mul4(r, g));
        store4(outL + i, ol);
        store4(outR + i, or_);
    }
    for (; i < n; ++i) {
        outL[i] += inL[i] * gain;
        outR[i] += inR[i] * gain;
    }
}

// Apply tanh soft-clip master limiter (cheap approximation: x*(27+x*x)/(27+9*x*x)).
inline void masterTanh(float* l, float* r, int n, float gain) {
    const __m128 g = set4(gain);
    const __m128 k27 = set4(27.0f);
    const __m128 k9 = set4(9.0f);
    int i = 0;
    for (; i + 3 < n; i += 4) {
        __m128 vl = mul4(load4(l + i), g);
        __m128 vr = mul4(load4(r + i), g);
        __m128 x2l = mul4(vl, vl);
        __m128 x2r = mul4(vr, vr);
        __m128 numl = mul4(vl, add4(k27, x2l));
        __m128 numr = mul4(vr, add4(k27, x2r));
        __m128 denl = add4(k27, mul4(k9, x2l));
        __m128 denr = add4(k27, mul4(k9, x2r));
        // rcp via Newton-Raphson (one iteration)
        __m128 rcpL = _mm_rcp_ps(denl);
        rcpL = mul4(rcpL, sub4(set4(2.0f), mul4(denl, rcpL)));
        __m128 rcpR = _mm_rcp_ps(denr);
        rcpR = mul4(rcpR, sub4(set4(2.0f), mul4(denr, rcpR)));
        vl = mul4(numl, rcpL);
        vr = mul4(numr, rcpR);
        store4(l + i, vl);
        store4(r + i, vr);
    }
    for (; i < n; ++i) {
        float xl = l[i] * gain; l[i] = xl * (27.0f + xl * xl) / (27.0f + 9.0f * xl * xl);
        float xr = r[i] * gain; r[i] = xr * (27.0f + xr * xr) / (27.0f + 9.0f * xr * xr);
    }
}

// ---------------------------------------------------------------- dithering ---

// Triangular dithering noise shaping for 16-bit export (SSE2).
inline void dither16(float* l, float* r, int n) {
    const __m128  ditherL = _mm_set1_ps((float) (rand() & 0xFFFF) / 65535.0f);
    const __m128  ditherR = _mm_set1_ps((float) (rand() & 0xFFFF) / 65535.0f);
    int i = 0;
    for (; i + 3 < n; i += 4) {
        __m128 dL = _mm_add_ps(load4(l + i), ditherL);
        __m128 dR = _mm_add_ps(load4(r + i), ditherR);
        __m128 qL = _mm_set1_ps(0.5f);
        __m128 qR = _mm_set1_ps(0.5f);
        dL = _mm_add_ps(dL, qL);  // round-to-nearest
        dR = _mm_add_ps(dR, qR);
        __m128 iL = _mm_cmpgt_ps(_mm_setzero_ps(), dL);  // positive = 1, negative = 0
        __m128 iR = _mm_cmpgt_ps(_mm_setzero_ps(), dR);
        __m128 one = _mm_set1_ps(1.0f);
        dL = _mm_sub_ps(one, _mm_or_ps(_mm_andnot_ps(iL, one), _mm_and_ps(iL, _mm_setzero_ps())));
        dR = _mm_sub_ps(one, _mm_or_ps(_mm_andnot_ps(iR, one), _mm_and_ps(iR, _mm_setzero_ps())));
        store4(l + i, dL);
        store4(r + i, dR);
    }
    for (; i < n; ++i) {
        l[i] += (float) (rand() & 0xFFFF) / 65535.0f;
        r[i] += (float) (rand() & 0xFFFF) / 65535.0f;
        if (l[i] > 1.0f) l[i] = 1.0f;
        if (l[i] < -1.0f) l[i] = -1.0f;
        if (r[i] > 1.0f) r[i] = 1.0f;
        if (r[i] < -1.0f) r[i] = -1.0f;
    }
}

// ---------------------------------------------------------------- utility ---

// Clamp four floats at once (SSE2).
inline __m128 clamp4(__m128 v, __m128 lo, __m128 hi) {
    __m128 vlo = _mm_min_ps(v, hi);
    return _mm_max_ps(vlo, lo);
}

// Watt distortion (polynomial: x + 0.5*x^3 + 0.045*x^5) - SSE2 version.
inline __m128 wattDistort4(__m128 x) {
    const __m128 k0_5 = set4(0.5f);
    const __m128 k0_045 = set4(0.045f);
    __m128 x2 = mul4(x, x);        // x^2
    __m128 x3 = mul4(x2, x);       // x^3
    // polynomial: x + 0.5*x^3 + 0.045*x^5
    // x^5 = x^2 * x^2 * x = x2 * x2 * x
    __m128 x5 = mul4(x2, mul4(x2, x));
    return add4(mul4(x, set4(1.0f)),              // x
                add4(mul4(x3, k0_5),            // 0.5*x^3
                     mul4(x5, k0_045)));       // 0.045*x^5
}

// Soft-clip distorter using tanh approximation (SSE2).
inline __m128 softClip4(__m128 x) {
    // Approximation: tanh(x) ≈ x*(27+x*x)/(27+9*x*x)
    const __m128 k27 = set4(27.0f);
    const __m128 k9 = set4(9.0f);
    __m128 x2 = mul4(x, x);      // x^2
    // x*(27+x*x) = 27*x + x*x*x
    __m128 num = add4(mul4(x, k27), mul4(x2, x));  // 27*x + x^3
    // (27+9*x*x) = 27 + 9*x^2
    __m128 den = add4(k27, mul4(k9, x2));           // 27 + 9*x^2
    // rcp via Newton-Raphson (one iteration)
    __m128 rcp = _mm_rcp_ps(den);
    rcp = mul4(rcp, sub4(set4(2.0f), mul4(den, rcp)));
    return mul4(num, rcp);
}

// Peak of stereo buffer (max abs across both channels), SSE.
inline float peakStereo(const float* l, const float* r, int n) {
    __m128 maxV = set4(0.0f);
    int i = 0;
    for (; i + 3 < n; i += 4) {
        __m128 vl = abs4(load4(l + i));
        __m128 vr = abs4(load4(r + i));
        __m128 m = max4(vl, vr);
        maxV = max4(maxV, m);
    }
    float best = hmax4(maxV);
    for (; i < n; ++i) {
        best = std::max(best, std::fabsf(l[i]));
        best = std::max(best, std::fabsf(r[i]));
    }
    return best;
}

// RMS of stereo buffer.
inline float rmsStereo(const float* l, const float* r, int n) {
    double sum = 0.0;
    int i = 0;
    for (; i + 3 < n; i += 4) {
        __m128 vl = load4(l + i);
        __m128 vr = load4(r + i);
        __m128 s2 = add4(mul4(vl, vl), mul4(vr, vr));
        sum += hsum4(s2);
    }
    for (; i < n; ++i) { sum += (double) l[i] * l[i] + (double) r[i] * r[i]; }
    return (float) std::sqrt(sum / std::max(1, n));
}

// Zero a float buffer (SSE).
inline void clearBuf(float* p, int n) {
    __m128 z = set4(0.0f);
    int i = 0;
    for (; i + 3 < n; i += 4) { store4(p + i, z); }
    for (; i < n; ++i) p[i] = 0.0f;
}

} // namespace axon::simd
