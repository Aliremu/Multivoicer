#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <ranges>
#include <print>
#include <type_traits>
#include <numbers>
#include <numeric>
#include <matplot/matplot.h>
#include "cqueue.h"
#include "src/PGFFT.h"

namespace std {
    template<class T>
    struct is_implicit_lifetime
            : std::bool_constant<
                std::is_trivially_copyable_v<T> ||
                std::is_trivially_destructible_v<T>
            > {
    };

    template<class T>
    inline constexpr bool is_implicit_lifetime_v =
            is_implicit_lifetime<T>::value;

    template<class T>
        requires (std::is_trivially_copyable_v<T> && std::is_implicit_lifetime_v<T>)
    T* start_lifetime_as(void* p) noexcept {
        return std::launder(static_cast<T*>(std::memmove(p, p, sizeof(T))));
    }

    template<class T>
        requires (std::is_trivially_copyable_v<T> && std::is_implicit_lifetime_v<T>)
    T* start_lifetime_as_array(void* p, std::size_t n) noexcept {
        if (n == 0)
            return static_cast<T*>(p);
        else
            return std::launder(static_cast<T*>(std::memmove(p, p, sizeof(T) * n)));
    }
}

std::vector<std::byte> ReadFile(const std::filesystem::path& path) {
    std::ifstream inputFile(path, std::ios::binary);
    if (!inputFile.is_open()) {
        std::cerr << "Error: Could not open the file " << path << std::endl;
        return {};
    }
    auto size = std::filesystem::file_size(path);
    std::vector<std::byte> buffer(size);
    inputFile.read(reinterpret_cast<char*>(buffer.data()), size);

    if (!inputFile) {
        std::cerr << "Error: Only " << inputFile.gcount() << " bytes could be read!" << std::endl;
    }
    inputFile.close();

    return buffer;
}

enum class WaveFormat : uint16_t {
    PCM = 0x0001,
    IEEE_Float = 0x0003,
    ALAW = 0x0006,
    MULAW = 0x0007,
    Extensible = 0xFFFE,
};

struct SampleRate {
    uint32_t Rate;

    explicit SampleRate(uint32_t rate) : Rate(rate) {
    }
};

template<>
struct std::formatter<SampleRate> : std::formatter<std::string> {
    auto format(const SampleRate& fmt, auto& ctx) const {
        std::string s = std::format(
            "SampleRate {{ Rate: {} }}", fmt.Rate);

        return std::formatter<std::string>::format(s, ctx);
    }
};

struct WaveHeader {
    std::array<char, 4> RiffId;
    uint32_t ChunkSize;
    std::array<char, 4> WaveId;
    std::array<char, 4> FmtId;
    uint32_t FmtSize;
    WaveFormat Format;
    uint16_t NumChannels;
    SampleRate SampleRate;
    uint32_t ByteRate;
    uint16_t BlockAlign;
    uint16_t BitsPerSample;
    std::array<char, 4> DataId;
    uint32_t DataSize;
};

template<>
struct std::formatter<WaveFormat> : std::formatter<int> {
    auto format(const WaveFormat& fmt, auto& ctx) const {
        return std::formatter<int>::format(static_cast<int>(fmt), ctx);
    }
};

template<>
struct std::formatter<WaveHeader> : std::formatter<std::string> {
    auto format(const WaveHeader& h, auto& ctx) const {
        auto arr_to_str = [](const std::array<char, 4>& arr) {
            return std::string(arr.data(), arr.size());
        };

        std::string s = std::format(
            R"(WaveHeader {{
    RiffId: '{}',
    ChunkSize: {},
    WaveId: '{}',
    FmtId: '{}',
    FmtSize: {},
    Format: {},
    NumChannels: {},
    SampleRate: {},
    ByteRate: {},
    BlockAlign: {},
    BitsPerSample: {},
    DataId: '{}',
    DataSize: {}
}})",
            arr_to_str(h.RiffId),
            h.ChunkSize,
            arr_to_str(h.WaveId),
            arr_to_str(h.FmtId),
            h.FmtSize,
            h.Format,
            h.NumChannels,
            h.SampleRate,
            h.ByteRate,
            h.BlockAlign,
            h.BitsPerSample,
            arr_to_str(h.DataId),
            h.DataSize
        );

        return std::formatter<std::string>::format(s, ctx);
    }
};

enum class SampleFormat : uint8_t {
    I16 = 0,
    U16,
    I32,
    U32,
    F32,
    F64,
};

template<SampleFormat Format>
consteval auto GetSampleType() {
    if constexpr (Format == SampleFormat::I16)
        return int16_t{};
    else if constexpr (Format == SampleFormat::U16)
        return uint16_t{};
    else if constexpr (Format == SampleFormat::I32)
        return int32_t{};
    else if constexpr (Format == SampleFormat::U32)
        return uint32_t{};
    else if constexpr (Format == SampleFormat::F32)
        return float{};
    else if constexpr (Format == SampleFormat::F64)
        return double{};
}

template<SampleFormat Format>
consteval auto GetSampleMax() {
    if constexpr (Format == SampleFormat::I16)
        return std::numeric_limits<int16_t>::max();
    else if constexpr (Format == SampleFormat::U16)
        return std::numeric_limits<uint16_t>::max();
    else if constexpr (Format == SampleFormat::I32)
        return std::numeric_limits<int32_t>::max();
    else if constexpr (Format == SampleFormat::U32)
        return std::numeric_limits<uint32_t>::max();
    else if constexpr (Format == SampleFormat::F32)
        return 1.0f;
    else if constexpr (Format == SampleFormat::F64)
        return 1.0;
}

template<SampleFormat Format>
struct Sample {
    using Type = decltype(GetSampleType<Format>());
    static constexpr Type max = GetSampleMax<Format>();
    Type Value{};

    Sample(Type value) : Value{value} {
    }

    Sample(const Sample&) = default;

    Sample(Sample&&) = default;

    Sample& operator=(const Sample&) = default;

    Sample& operator=(Sample&&) = default;

    template<SampleFormat To>
    Sample<To> ConvertTo() {
        return (Value / max) * Sample<To>::max;
    }
};

class WaveAudio {
public:
    WaveHeader Header;

    WaveAudio(const WaveHeader& header, std::vector<std::byte> data) : Header{header}, m_Data{std::move(data)} {
    }

    template<SampleFormat Format>
    auto GetSamples() {
        auto numSamples = Header.DataSize / (Header.BitsPerSample / 8);
        auto view = std::span{m_Data};

        return std::span{
            std::start_lifetime_as_array<Sample<SampleFormat::I16> >(view.data() + sizeof(WaveHeader), numSamples),
            numSamples
        };
    }

private:
    friend std::expected<void, std::string> ExportWave(WaveAudio& wave, const std::filesystem::path& path);

    std::vector<std::byte> m_Data;
};

WaveAudio LoadWaveFile(const std::filesystem::path& path) {
    auto bytes = ReadFile(path);
    auto view = std::span{bytes};

    auto header = std::start_lifetime_as<WaveHeader>(view.data());

    return WaveAudio{*header, std::move(bytes)};
}

inline constexpr auto pi_2 = 2.0f * std::numbers::pi_v<float>;

Sample<SampleFormat::I16> GenerateSinWave(float freq, size_t sample, SampleRate sampleRate) {
    return Sample<SampleFormat::I16>{
        static_cast<int16_t>(std::sinf(freq * pi_2 * static_cast<float>(sample) / sampleRate.Rate)
                             * std::numeric_limits<Sample<SampleFormat::I16>::Type>::max()),
    };
}

std::expected<void, std::string> ExportWave(WaveAudio& wave, const std::filesystem::path& path) {
    std::ofstream file{path, std::ios::binary};

    auto data = std::start_lifetime_as_array<char>(wave.m_Data.data(), wave.m_Data.size());
    file.write(data, wave.m_Data.size());

    return {};
}

float DetectPitchSIMD(std::span<Sample<SampleFormat::I16> > block, SampleRate sampleRate) {
    constexpr size_t windowSize = 2048;
    constexpr size_t minLag = 40;
    constexpr size_t maxLag = 600;
    constexpr float threshold = 0.15f;

    static gto::cqueue<Sample<SampleFormat::I16> > queue{4096};

    for (size_t i = 0; i < block.size(); ++i) {
        if (queue.full()) {
            queue.pop_front();
        }

        queue.push_back(block[i]);
    }

    if (queue.size() < windowSize + maxLag) return 0.0f;

    // --- Step 1: normalize to float ---
    std::vector<float> bufF(windowSize + maxLag);
    for (size_t i = 0; i < bufF.size(); ++i)
        bufF[i] = queue[i].Value * (1.0f / 32768.0f);

    // --- Step 2: difference function (YIN) ---
    std::vector<float> d(maxLag + 1, 0.0f);
    for (size_t tau = 1; tau <= maxLag; ++tau) {
        auto span1 = std::span(bufF).first(windowSize);
        auto span2 = std::span(bufF).subspan(tau, windowSize);
        d[tau] = std::transform_reduce(
            span1.begin(), span1.end(),
            span2.begin(),
            0.0f,
            std::plus<>{},
            [](float x, float y) {
                float diff = x - y;
                return diff * diff;
            }
        );
    }

    // --- Step 3: cumulative mean normalized difference ---
    std::vector<float> cmndf(maxLag + 1);
    float cumulative = 0.0f;
    for (size_t tau = 1; tau <= maxLag; ++tau) {
        cumulative += d[tau];
        cmndf[tau] = d[tau] * tau / cumulative;
    }

    // --- Step 4: pick first minimum below threshold ---
    size_t bestLag = minLag;
    for (size_t tau = minLag; tau <= maxLag; ++tau) {
        if (cmndf[tau] < threshold) {
            bestLag = tau;
            break;
        }
    }

    return sampleRate.Rate / static_cast<float>(bestLag);
}

std::vector<float> midiChordToFreqs(
    const std::vector<int>& midiNotes
) {
    std::vector<float> freqs;
    for (int note: midiNotes) {
        float f = 440.0f * std::pow(2.0f, (note - 69) / 12.0f);
        freqs.push_back(f);

        // include harmonics
        for (int h = 2; h <= 6; ++h)
            freqs.push_back(f * h);
    }
    return freqs;
}

void ifft(PGFFT& fft, std::vector<std::complex<double> >& data) {
    for (auto& c: data) c = std::conj(c);
    fft.apply(data.data());
    const double invN = 1.0 / data.size();
    for (auto& c: data) c = std::conj(c) * invN;
}

inline double hann(int i, int N) {
    return 0.5 * (1.0 - std::cos(pi_2 * i / (N - 1)));
}

void spectralPullToFreq(
    std::vector<std::complex<double> >& spec,
    float sampleRate,
    float targetFreq
) {
    const int N = spec.size();
    const float binHz = sampleRate / N;

    int targetBin = int(targetFreq / binHz);
    if (targetBin <= 0 || targetBin >= N / 2) return;

    std::vector<std::complex<double> > out(N, {0.0, 0.0});

    for (int i = 1; i < N / 2; ++i) {
        double dist = std::abs(i - targetBin);
        double pull = std::exp(-dist * 0.15f); // softness

        out[targetBin] += spec[i] * pull;
    }

    // mirror for real signal
    for (int i = 1; i < N / 2; ++i)
        out[N - i] = std::conj(out[i]);

    spec = std::move(out);
}

int main() {
    using namespace matplot;

    std::vector<double> x = linspace(0, 2 * pi * 100000);
    // std::vector<double> y1 = transform(x, [](auto x) { return sin(x); });
    // std::vector<double> y2 = transform(x, [](auto x) { return sin(x - 0.25); });
    // std::vector<double> y3 = transform(x, [](auto x) { return sin(x - 0.5); });

    auto wave = LoadWaveFile("assets/Waves.wav");
    auto header = wave.Header;
    std::println("{}", header);

    const auto BLOCK_SIZE = 192zu;
    auto samples = std::ranges::to<std::vector>(wave.GetSamples<SampleFormat::I16>() | std::views::transform([](auto& sample) {
        return sample.Value;
    }));
    plot(x, samples, "g");
    show();

    // for (const auto& [i, block]: samples | std::views::chunk(BLOCK_SIZE) | std::views::enumerate) {
    //     auto frame = std::ranges::to<std::vector>(block | std::views::stride(header.NumChannels));
    // }
    // auto wave = LoadWaveFile("assets/Waves.wav");
    // auto header = wave.Header;
    // std::println("{}", header);
    //
    // const auto BLOCK_SIZE = 192zu;
    // auto samples = wave.GetSamples<SampleFormat::I16>();
    //
    // constexpr int FFT_SIZE = 1024; // power of two for sanity
    // PGFFT fft(FFT_SIZE);
    //
    // std::vector<std::complex<double> > fftIn(FFT_SIZE);
    // std::vector<std::complex<double> > fftOut(FFT_SIZE);
    //
    // std::vector<float> overlap(FFT_SIZE, 0.0f);
    //
    // for (const auto& [i, block]: samples | std::views::chunk(BLOCK_SIZE) | std::views::enumerate) {
    //     auto frame = std::ranges::to<std::vector>(block | std::views::stride(header.NumChannels));
    //
    //     float pitch = DetectPitchSIMD(frame, header.SampleRate);
    //     // if (pitch < 40.0f || pitch > 1000.0f) continue;
    //
    //     std::fill(fftIn.begin(), fftIn.end(), std::complex<double>{0, 0});
    //
    //     for (int n = 0; n < FFT_SIZE && n < (int) frame.size(); ++n) {
    //         double x = frame[n].ConvertTo<SampleFormat::F64>().Value;
    //         fftIn[n] = {x * hann(n, FFT_SIZE), 0.0};
    //     }
    //
    //     fft.apply(fftIn.data(), fftOut.data());
    //
    //     spectralPullToFreq(fftOut, header.SampleRate.Rate, pitch);
    //
    //     ifft(fft, fftOut);
    //
    //     for (int n = 0; n < BLOCK_SIZE && n < FFT_SIZE; ++n) {
    //         double w = hann(n, FFT_SIZE);
    //         float v = fftOut[n].real() * w + overlap[n];
    //
    //         overlap[n] = fftOut[n + BLOCK_SIZE].real() * w;
    //
    //         v = std::clamp(v, -1.0f, 1.0f);
    //
    //         auto s = Sample<SampleFormat::F32>{v}.ConvertTo<SampleFormat::I16>();
    //
    //         block[n] = s;
    //     }
    // }
    //
    // auto _ = ExportWave(wave, "assets/Multivoicer.wav");
}

void GuitarToPitch() {
    auto wave = LoadWaveFile("assets/Waves.wav");
    auto header = wave.Header;
    std::println("{}", header);

    const auto BLOCK_SIZE = 192zu;
    auto samples = wave.GetSamples<SampleFormat::I16>();
    auto copy = std::vector(samples.begin(), samples.end());

    struct SineOsc {
        float phase = 0.0f;
        SampleRate sampleRate;

        SineOsc(SampleRate sr) : sampleRate(sr) {
        }

        Sample<SampleFormat::F32> next(float freq) {
            float value = std::sin(phase * pi_2);
            phase += freq / sampleRate.Rate;
            if (phase >= 1.0f) phase -= 1.0f;
            return value;
        }

        // optional: smoothly glide to a new frequency over time
        Sample<SampleFormat::F32> next(float targetFreq, float currentFreq, float smoothFactor = 0.01f) {
            float freq = currentFreq + (targetFreq - currentFreq) * smoothFactor;
            return next(freq);
        }
    };

    SineOsc osc(header.SampleRate);
    float currentFreq = 0.0f;

    auto GenerateSinWaveFromPhase = [](SineOsc& osc, float freq) {
        return osc.next(freq);
    };

    for (const auto& [i, block]: samples | std::views::chunk(BLOCK_SIZE) | std::views::enumerate) {
        auto frame = std::ranges::to<std::vector>(block | std::views::stride(header.NumChannels));
        auto pitch = DetectPitchSIMD(frame, header.SampleRate);

        if (pitch > 800.0f) {
            pitch = 0.0f;
        }
        std::println("Detected pitch: {}", pitch);

        for (auto [j, frame]: block | std::views::chunk(header.NumChannels) | std::views::enumerate) {
            currentFreq += (pitch - 10.0f - currentFreq) * 0.01f; // adjust 0.01f for smoothness
            auto sample = GenerateSinWaveFromPhase(osc, currentFreq).ConvertTo<SampleFormat::I16>();
            frame[0] = sample;
            frame[1] = sample;
        }
    }

    auto _ = ExportWave(wave, "assets/Test.wav");
}
