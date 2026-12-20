#pragma once
// A small radix-2 FFT for the effects that need one (the convolution reverb, the spectrum analyzer, the EQ's live
// spectrum): complex, in place, power-of-two sizes, twiddles computed once. Not the fastest there is; enough for
// partitions of a few hundred samples and analysis a few times a second. (Decision D9: own code until a DSP library
// comes in for time stretching.)
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace me::audio {

class Fft {
public:
    explicit Fft(uint32_t size = 0) { resize(size); }

    void resize(uint32_t size) {
        n_ = size;
        twiddle_.resize(size / 2);
        for (uint32_t i = 0; i < size / 2; ++i) {
            const double a = -2.0 * 3.14159265358979323846 * static_cast<double>(i) / static_cast<double>(size);
            twiddle_[i] = {static_cast<float>(std::cos(a)), static_cast<float>(std::sin(a))};
        }
        reversed_.resize(size);
        uint32_t bits = 0;
        while ((1u << bits) < size) ++bits;
        for (uint32_t i = 0; i < size; ++i) {
            uint32_t r = 0;
            for (uint32_t b = 0; b < bits; ++b)
                if (i & (1u << b)) r |= 1u << (bits - 1 - b);
            reversed_[i] = r;
        }
    }
    uint32_t size() const { return n_; }

    // In place; `inverse` divides by the size.
    void transform(std::complex<float>* data, bool inverse) const {
        for (uint32_t i = 0; i < n_; ++i)
            if (i < reversed_[i]) std::swap(data[i], data[reversed_[i]]);
        for (uint32_t len = 2; len <= n_; len <<= 1) {
            const uint32_t half = len / 2, step = n_ / len;
            for (uint32_t i = 0; i < n_; i += len)
                for (uint32_t j = 0; j < half; ++j) {
                    std::complex<float> w = twiddle_[j * step];
                    if (inverse) w = std::conj(w);
                    const std::complex<float> u = data[i + j], v = data[i + j + half] * w;
                    data[i + j] = u + v;
                    data[i + j + half] = u - v;
                }
        }
        if (inverse) {
            const float k = 1.0f / static_cast<float>(n_);
            for (uint32_t i = 0; i < n_; ++i) data[i] *= k;
        }
    }

private:
    uint32_t n_ = 0;
    std::vector<std::complex<float>> twiddle_;
    std::vector<uint32_t> reversed_;
};

}  // namespace me::audio
