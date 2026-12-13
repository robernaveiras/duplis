#include "fingerprint.h"

#include <QCryptographicHash>
#include <QFile>

#include <algorithm>
#include <array>
#include <cmath>

namespace Fingerprint {

namespace {

constexpr int kDctSize = 32;
constexpr double kPi = 3.14159265358979323846;

struct DctTable {
    std::array<std::array<double, kDctSize>, 9> cosTable{};

    DctTable() {
        for (int u = 0; u < 9; ++u) {
            const double scale = (u == 0) ? std::sqrt(1.0 / kDctSize) : std::sqrt(2.0 / kDctSize);
            for (int x = 0; x < kDctSize; ++x) {
                cosTable[u][x] = scale * std::cos(((2.0 * x + 1.0) * u * kPi) / (2.0 * kDctSize));
            }
        }
    }
};

const DctTable &dctTable() {
    static const DctTable table;
    return table;
}

uint64_t hashFromCoefficients(const std::array<double, 64> &coeffs) {
    std::array<double, 64> sorted = coeffs;
    std::nth_element(sorted.begin(), sorted.begin() + 32, sorted.end());
    const double median = sorted[32];
    uint64_t hash = 0;
    for (int i = 0; i < 64; ++i) {
        if (coeffs[i] > median)
            hash |= (uint64_t{1} << i);
    }
    return hash;
}

}  // namespace

FrameSignature computeFrame(const uint8_t *rgb24, int width, int height, double timestampSec) {
    FrameSignature sig;
    sig.timestampSec = timestampSec;
    if (!rgb24 || width <= 0 || height <= 0)
        return sig;

    // Step 1: Compute luminance image + row/column statistics for letterbox cropping.
    const int totalPixels = width * height;
    std::vector<float> luma(static_cast<size_t>(totalPixels));
    std::vector<float> rowMean(static_cast<size_t>(height), 0.0f);
    std::vector<uint8_t> rowMax(static_cast<size_t>(height), 0);
    std::vector<float> colMean(static_cast<size_t>(width), 0.0f);
    std::vector<uint8_t> colMax(static_cast<size_t>(width), 0);

    for (int y = 0; y < height; ++y) {
        const uint8_t *row = rgb24 + static_cast<size_t>(y) * width * 3;
        float rSum = 0.0f;
        uint8_t rMax = 0;
        for (int x = 0; x < width; ++x) {
            const float r = row[x * 3];
            const float g = row[x * 3 + 1];
            const float b = row[x * 3 + 2];
            const float lum = 0.299f * r + 0.587f * g + 0.114f * b;
            luma[static_cast<size_t>(y) * width + x] = lum;
            rSum += lum;
            const uint8_t l8 = static_cast<uint8_t>(std::clamp(lum, 0.0f, 255.0f));
            if (l8 > rMax)
                rMax = l8;
            colMean[static_cast<size_t>(x)] += lum;
            if (l8 > colMax[static_cast<size_t>(x)])
                colMax[static_cast<size_t>(x)] = l8;
        }
        rowMean[static_cast<size_t>(y)] = rSum / width;
        rowMax[static_cast<size_t>(y)] = rMax;
    }
    for (int x = 0; x < width; ++x)
        colMean[static_cast<size_t>(x)] /= height;

    // Trim outer black bars (letterbox / pillarbox), capped at 30% per edge.
    const int maxTrimY = (height * 3) / 10;
    const int maxTrimX = (width * 3) / 10;
    int top = 0;
    while (top < maxTrimY && rowMean[top] < 16.0f && rowMax[top] < 38)
        ++top;
    int bottom = height - 1;
    while (bottom > height - 1 - maxTrimY && rowMean[bottom] < 16.0f && rowMax[bottom] < 38)
        --bottom;
    int left = 0;
    while (left < maxTrimX && colMean[left] < 16.0f && colMax[left] < 38)
        ++left;
    int right = width - 1;
    while (right > width - 1 - maxTrimX && colMean[right] < 16.0f && colMax[right] < 38)
        --right;

    int cropW = right - left + 1;
    int cropH = bottom - top + 1;
    if (cropW < width / 3 || cropH < height / 3) {
        top = 0;
        left = 0;
        cropW = width;
        cropH = height;
    }

    // Step 2: Entropy & compact YCbCr color histogram on the cropped content area.
    double sumLum = 0.0;
    double sumLumSq = 0.0;
    std::array<int, 8> yBins{};
    std::array<int, 4> cbBins{};
    std::array<int, 4> crBins{};
    const int cropPixels = cropW * cropH;

    for (int y = top; y < top + cropH; ++y) {
        const uint8_t *row = rgb24 + static_cast<size_t>(y) * width * 3;
        for (int x = left; x < left + cropW; ++x) {
            const float lum = luma[static_cast<size_t>(y) * width + x];
            sumLum += lum;
            sumLumSq += static_cast<double>(lum) * lum;

            const int yBin = std::clamp(static_cast<int>(lum) >> 5, 0, 7);
            ++yBins[static_cast<size_t>(yBin)];

            const float r = row[x * 3];
            const float g = row[x * 3 + 1];
            const float b = row[x * 3 + 2];
            const float cb = 128.0f - 0.168736f * r - 0.331264f * g + 0.5f * b;
            const float cr = 128.0f + 0.5f * r - 0.418688f * g - 0.081312f * b;
            const int cbBin = std::clamp(static_cast<int>((cb - 64.0f) / 32.0f), 0, 3);
            const int crBin = std::clamp(static_cast<int>((cr - 64.0f) / 32.0f), 0, 3);
            ++cbBins[static_cast<size_t>(cbBin)];
            ++crBins[static_cast<size_t>(crBin)];
        }
    }

    const double mean = sumLum / cropPixels;
    const double variance = std::max(0.0, sumLumSq / cropPixels - mean * mean);
    const double stddev = std::sqrt(variance);
    sig.entropy = static_cast<uint8_t>(std::clamp(stddev * 3.0, 0.0, 255.0));

    for (int i = 0; i < 8; ++i)
        sig.colorHist[static_cast<size_t>(i)] = static_cast<uint8_t>(std::min(255, (yBins[i] * 255) / cropPixels));
    for (int i = 0; i < 4; ++i)
        sig.colorHist[static_cast<size_t>(8 + i)] = static_cast<uint8_t>(std::min(255, (cbBins[i] * 255) / cropPixels));
    for (int i = 0; i < 4; ++i)
        sig.colorHist[static_cast<size_t>(12 + i)] = static_cast<uint8_t>(std::min(255, (crBins[i] * 255) / cropPixels));

    // Step 3: Bilinear downsample cropped luminance to 32x32.
    std::array<std::array<double, kDctSize>, kDctSize> grid{};
    for (int dy = 0; dy < kDctSize; ++dy) {
        const double sy = top + ((dy + 0.5) * cropH) / kDctSize - 0.5;
        const int y0 = std::clamp(static_cast<int>(std::floor(sy)), top, top + cropH - 1);
        const int y1 = std::min(y0 + 1, top + cropH - 1);
        const double fy = std::clamp(sy - y0, 0.0, 1.0);
        for (int dx = 0; dx < kDctSize; ++dx) {
            const double sx = left + ((dx + 0.5) * cropW) / kDctSize - 0.5;
            const int x0 = std::clamp(static_cast<int>(std::floor(sx)), left, left + cropW - 1);
            const int x1 = std::min(x0 + 1, left + cropW - 1);
            const double fx = std::clamp(sx - x0, 0.0, 1.0);

            const double p00 = luma[static_cast<size_t>(y0) * width + x0];
            const double p10 = luma[static_cast<size_t>(y0) * width + x1];
            const double p01 = luma[static_cast<size_t>(y1) * width + x0];
            const double p11 = luma[static_cast<size_t>(y1) * width + x1];
            const double topVal = p00 + (p10 - p00) * fx;
            const double botVal = p01 + (p11 - p01) * fx;
            grid[dy][dx] = topVal + (botVal - topVal) * fy;
        }
    }

    // Step 4: Separable 2D DCT-II for frequencies u in [0..8], v in [0..7].
    const auto &cosT = dctTable().cosTable;
    std::array<std::array<double, 9>, kDctSize> rowDct{};
    for (int y = 0; y < kDctSize; ++y) {
        for (int u = 0; u < 9; ++u) {
            double sum = 0.0;
            for (int x = 0; x < kDctSize; ++x)
                sum += grid[y][x] * cosT[u][x];
            rowDct[y][u] = sum;
        }
    }

    std::array<std::array<double, 9>, 8> dct{};
    for (int v = 0; v < 8; ++v) {
        for (int u = 0; u < 9; ++u) {
            double sum = 0.0;
            for (int y = 0; y < kDctSize; ++y)
                sum += rowDct[y][u] * cosT[v][y];
            dct[v][u] = sum;
        }
    }

    // Extract 64 pure AC coefficients: (v,u) in 8x8 excluding DC (0,0), plus (0,8).
    // Horizontal mirroring negates odd horizontal frequencies u without recomputing DCT.
    std::array<double, 64> normalCoeffs{};
    std::array<double, 64> mirrorCoeffs{};
    int idx = 0;
    for (int v = 0; v < 8; ++v) {
        for (int u = 0; u < 8; ++u) {
            if (v == 0 && u == 0)
                continue;
            const double val = dct[v][u];
            normalCoeffs[idx] = val;
            mirrorCoeffs[idx] = (u & 1) ? -val : val;
            ++idx;
        }
    }
    normalCoeffs[63] = dct[0][8];
    mirrorCoeffs[63] = dct[0][8];  // u = 8 is even.

    sig.phash = hashFromCoefficients(normalCoeffs);
    sig.mirroredPhash = hashFromCoefficients(mirrorCoeffs);
    return sig;
}

double colorSimilarity(const std::array<uint8_t, 16> &a, const std::array<uint8_t, 16> &b) {
    // Each of the 3 sub-histograms (Y: 8 bins, Cb: 4 bins, Cr: 4 bins) sums to ~255,
    // so the maximum L1 distance per sub-histogram is 510 (1530 total).
    int l1 = 0;
    for (int i = 0; i < 16; ++i)
        l1 += std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i]));
    return std::clamp(1.0 - static_cast<double>(l1) / 1530.0, 0.0, 1.0);
}

double frameSimilarity(const FrameSignature &a, const FrameSignature &b, bool mirrored) {
    const uint64_t hashB = mirrored ? b.mirroredPhash : b.phash;
    const int dist = hamming64(a.phash, hashB);
    const double hashSim = std::clamp(1.0 - static_cast<double>(dist) / 64.0, 0.0, 1.0);
    const double colSim = colorSimilarity(a.colorHist, b.colorHist);
    return 0.80 * hashSim + 0.20 * colSim;
}

double computeEffectiveDuration(const QVector<FrameSignature> &frames, double totalDurationSec) {
    if (frames.isEmpty())
        return totalDurationSec;
    int first = -1;
    int last = -1;
    for (int i = 0; i < frames.size(); ++i) {
        if (frames[i].entropy >= kMinInformativeEntropy) {
            if (first < 0)
                first = i;
            last = i;
        }
    }
    if (first < 0)
        return totalDurationSec;
    const double span = frames[last].timestampSec - frames[first].timestampSec + 1.0;
    return std::clamp(span, 0.0, totalDurationSec > 0.0 ? totalDurationSec : span);
}

QVector<uint32_t> computeAudioFromPcm8k(const QByteArray &pcmS16Le) {
    const int sampleCount = pcmS16Le.size() / 2;
    constexpr int kWindow = 2000;  // 0.25 s at 8 kHz (4 Hz step).
    constexpr int kBands = 17;
    if (sampleCount < kWindow * 2)
        return {};

    const auto *samples = reinterpret_cast<const int16_t *>(pcmS16Le.constData());
    const int numWindows = sampleCount / kWindow;

    // Compute Goertzel energy across 17 logarithmically spaced bands (150 Hz .. 3600 Hz).
    std::array<double, kBands> coeffs{};
    for (int b = 0; b < kBands; ++b) {
        const double freq = 150.0 * std::pow(3600.0 / 150.0, static_cast<double>(b) / (kBands - 1));
        coeffs[b] = 2.0 * std::cos(2.0 * kPi * freq / 8000.0);
    }

    std::vector<std::array<double, kBands>> energies(static_cast<size_t>(numWindows));
    for (int w = 0; w < numWindows; ++w) {
        const int16_t *win = samples + w * kWindow;
        // Analyze a 512-sample sub-block at the center of each 0.25 s window for speed.
        const int16_t *sub = win + (kWindow - 512) / 2;
        for (int b = 0; b < kBands; ++b) {
            const double c = coeffs[b];
            double s0 = 0.0, s1 = 0.0, s2 = 0.0;
            for (int n = 0; n < 512; ++n) {
                s0 = (sub[n] / 32768.0) + c * s1 - s2;
                s2 = s1;
                s1 = s0;
            }
            const double power = s1 * s1 + s2 * s2 - c * s1 * s2;
            energies[w][b] = std::log1p(std::max(0.0, power));
        }
    }

    QVector<uint32_t> subprints;
    subprints.reserve(numWindows - 1);
    for (int w = 1; w < numWindows; ++w) {
        uint32_t bits = 0;
        for (int b = 0; b < 16; ++b) {
            // Bit 0..15: spectral-temporal sign of energy difference (Haitsma-Kalker style).
            const double diff = (energies[w][b] - energies[w][b + 1]) -
                                (energies[w - 1][b] - energies[w - 1][b + 1]);
            if (diff > 0.0)
                bits |= (uint32_t{1} << b);
            // Bit 16..31: static spectral slope sign across adjacent bands.
            if (energies[w][b] > energies[w][b + 1])
                bits |= (uint32_t{1} << (16 + b));
        }
        subprints.append(bits);
    }
    return subprints;
}

QByteArray computeQuickHash(const QString &path, qint64 fileSize) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const QByteArray sizeBytes = QByteArray::number(fileSize);
    hash.addData(sizeBytes);

    constexpr qint64 kChunk = 64 * 1024;
    if (fileSize <= kChunk * 3) {
        hash.addData(file.readAll());
    } else {
        hash.addData(file.read(kChunk));
        file.seek(fileSize / 2 - kChunk / 2);
        hash.addData(file.read(kChunk));
        file.seek(fileSize - kChunk);
        hash.addData(file.read(kChunk));
    }
    return hash.result();
}

QByteArray computeFullHash(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    constexpr qint64 kBuf = 1024 * 1024;
    QByteArray buffer;
    buffer.resize(kBuf);
    while (true) {
        const qint64 n = file.read(buffer.data(), kBuf);
        if (n <= 0)
            break;
        hash.addData(QByteArrayView(buffer.constData(), n));
    }
    return hash.result();
}

}  // namespace Fingerprint
