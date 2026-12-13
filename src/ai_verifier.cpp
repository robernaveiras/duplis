#include "ai_verifier.h"

#include "ffmpeg_extractor.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#ifdef DUPLIS_HAS_ONNX_HEADER
#include <dlfcn.h>
#include <onnxruntime_c_api.h>
#endif

QString AiVerifier::defaultModelPath() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    return base + QStringLiteral("/duplis/models/clip-vit-b32-vision.onnx");
}

#ifdef DUPLIS_HAS_ONNX_HEADER

struct AiVerifier::Impl {
    void *dlHandle = nullptr;
    const OrtApi *api = nullptr;
    OrtEnv *env = nullptr;
    OrtSessionOptions *opts = nullptr;
    OrtSession *session = nullptr;
    OrtMemoryInfo *memInfo = nullptr;
    QByteArray inputName;
    QByteArray outputName;

    ~Impl() {
        if (api) {
            if (memInfo) api->ReleaseMemoryInfo(memInfo);
            if (session) api->ReleaseSession(session);
            if (opts) api->ReleaseSessionOptions(opts);
            if (env) api->ReleaseEnv(env);
        }
        // Keep libonnxruntime.so mapped for the lifetime of the process: unloading
        // a C++ runtime with internal thread pools via dlclose can crash on exit.
    }
};

namespace {

bool checkStatus(const OrtApi *api, OrtStatus *st, QString *errOut = nullptr) {
    if (!st)
        return true;
    if (errOut)
        *errOut = QString::fromUtf8(api->GetErrorMessage(st));
    api->ReleaseStatus(st);
    return false;
}

void *openOnnxLibrary(QString &loadedPath) {
    static QMutex libMutex;
    static void *cachedHandle = nullptr;
    static QString cachedPath;
    QMutexLocker lock(&libMutex);
    if (cachedHandle) {
        loadedPath = cachedPath;
        return cachedHandle;
    }
    const QString homeRuntime =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
        QStringLiteral("/duplis/runtime/lib/libonnxruntime.so");
    const QStringList candidates = {
        QStringLiteral("/usr/lib/libonnxruntime.so"),
        QStringLiteral("/usr/lib/libonnxruntime.so.1"),
        QStringLiteral("libonnxruntime.so"),
        QStringLiteral("libonnxruntime.so.1"),
        homeRuntime,
        homeRuntime + QStringLiteral(".1"),
    };
    for (const QString &cand : candidates) {
        if (void *h = dlopen(cand.toUtf8().constData(), RTLD_LAZY | RTLD_LOCAL)) {
            cachedHandle = h;
            cachedPath = cand;
            loadedPath = cand;
            return h;
        }
    }
    return nullptr;
}

}  // namespace

AiVerifier::AiVerifier(const QString &modelPath) {
    initialize(modelPath.isEmpty() ? defaultModelPath() : modelPath);
}

AiVerifier::~AiVerifier() {
    delete m_impl;
    m_impl = nullptr;
}

bool AiVerifier::initialize(const QString &modelPath) {
    m_status = AiStatus{};
    m_status.modelPath = modelPath;

    if (!QFileInfo::exists(modelPath)) {
        m_status.detail = QStringLiteral("Model file not found: %1").arg(modelPath);
        return false;
    }

    QString libPath;
    void *handle = openOnnxLibrary(libPath);
    if (!handle) {
        m_status.detail = QStringLiteral("libonnxruntime.so not found");
        return false;
    }

    using GetApiBaseFn = const OrtApiBase *(*)();
    auto getApiBase = reinterpret_cast<GetApiBaseFn>(dlsym(handle, "OrtGetApiBase"));
    if (!getApiBase) {
        dlclose(handle);
        m_status.detail = QStringLiteral("OrtGetApiBase symbol missing");
        return false;
    }

    // Request API version 17 for compatibility across ONNX Runtime 1.17 .. 1.32+.
    const OrtApi *api = getApiBase()->GetApi(17);
    if (!api) {
        dlclose(handle);
        m_status.detail = QStringLiteral("ONNX Runtime API v17 unsupported");
        return false;
    }

    auto *impl = new Impl;
    impl->dlHandle = handle;
    impl->api = api;

    QString err;
    if (!checkStatus(api, api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "duplis", &impl->env), &err) ||
        !checkStatus(api, api->CreateSessionOptions(&impl->opts), &err)) {
        delete impl;
        m_status.detail = err;
        return false;
    }

    checkStatus(api, api->SetSessionGraphOptimizationLevel(impl->opts, ORT_ENABLE_ALL));
    checkStatus(api, api->SetIntraOpNumThreads(impl->opts, 4));

    // Try CUDA execution provider only when its shared provider library is present,
    // avoiding stderr noise on CPU-only ONNX Runtime builds.
    const QString libDir = QFileInfo(libPath).absolutePath();
    const bool hasCudaProviderLib =
        QFileInfo::exists(libDir + QStringLiteral("/libonnxruntime_providers_cuda.so")) ||
        QFileInfo::exists(QStringLiteral("/usr/lib/libonnxruntime_providers_cuda.so"));

    m_status.usingCuda = false;
    m_status.provider = QStringLiteral("CPU");
    if (hasCudaProviderLib) {
        OrtCUDAProviderOptions cudaOpts{};
        cudaOpts.device_id = 0;
        OrtStatus *cudaSt = api->SessionOptionsAppendExecutionProvider_CUDA(impl->opts, &cudaOpts);
        if (cudaSt == nullptr) {
            m_status.usingCuda = true;
            m_status.provider = QStringLiteral("CUDA");
        } else {
            api->ReleaseStatus(cudaSt);
        }
    }

    const QByteArray modelUtf8 = modelPath.toUtf8();
    if (!checkStatus(api, api->CreateSession(impl->env, modelUtf8.constData(), impl->opts, &impl->session), &err)) {
        delete impl;
        m_status.detail = err;
        return false;
    }

    if (!checkStatus(api, api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &impl->memInfo), &err)) {
        delete impl;
        m_status.detail = err;
        return false;
    }

    OrtAllocator *alloc = nullptr;
    if (!checkStatus(api, api->GetAllocatorWithDefaultOptions(&alloc), &err)) {
        delete impl;
        m_status.detail = err;
        return false;
    }

    // Discover the vision model's input and image_embeds output tensor names.
    size_t numInputs = 0;
    size_t numOutputs = 0;
    if (!checkStatus(api, api->SessionGetInputCount(impl->session, &numInputs), &err) ||
        !checkStatus(api, api->SessionGetOutputCount(impl->session, &numOutputs), &err) ||
        numInputs == 0 || numOutputs == 0) {
        delete impl;
        m_status.detail = err.isEmpty() ? QStringLiteral("ONNX model has no inputs or outputs") : err;
        return false;
    }

    char *inName = nullptr;
    if (!checkStatus(api, api->SessionGetInputName(impl->session, 0, alloc, &inName), &err)) {
        delete impl;
        m_status.detail = err;
        return false;
    }
    impl->inputName = QByteArray(inName);
    alloc->Free(alloc, inName);

    // Prefer "image_embeds" if present (Xenova CLIP exports image_embeds + last_hidden_state).
    for (size_t i = 0; i < numOutputs; ++i) {
        char *outName = nullptr;
        if (checkStatus(api, api->SessionGetOutputName(impl->session, i, alloc, &outName))) {
            const QByteArray candidate(outName);
            alloc->Free(alloc, outName);
            if (i == 0 || candidate == "image_embeds" || candidate == "pooler_output") {
                impl->outputName = candidate;
                if (candidate == "image_embeds")
                    break;
            }
        }
    }

    m_impl = impl;
    m_status.available = true;
    m_status.detail = QStringLiteral("%1 (%2)").arg(m_status.provider, QFileInfo(modelPath).fileName());
    return true;
}

std::vector<float> AiVerifier::embedImage(const QImage &image) {
    QMutexLocker lock(&m_mutex);
    if (!m_impl || !m_status.available || image.isNull())
        return {};

    constexpr int kSize = 224;
    const QImage rgb = image.scaled(kSize, kSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_RGB888);

    // CLIP normalization constants (OpenAI ViT-B/32).
    static constexpr std::array<float, 3> kMean = {0.48145466f, 0.4578275f, 0.40821073f};
    static constexpr std::array<float, 3> kStd = {0.26862954f, 0.26130258f, 0.27577711f};

    std::vector<float> inputData(3 * kSize * kSize);
    for (int y = 0; y < kSize; ++y) {
        const uint8_t *line = rgb.constScanLine(y);
        for (int x = 0; x < kSize; ++x) {
            const int px = y * kSize + x;
            inputData[0 * kSize * kSize + px] = (line[x * 3 + 0] / 255.0f - kMean[0]) / kStd[0];
            inputData[1 * kSize * kSize + px] = (line[x * 3 + 1] / 255.0f - kMean[1]) / kStd[1];
            inputData[2 * kSize * kSize + px] = (line[x * 3 + 2] / 255.0f - kMean[2]) / kStd[2];
        }
    }

    const int64_t shape[4] = {1, 3, kSize, kSize};
    OrtValue *inputTensor = nullptr;
    const OrtApi *api = m_impl->api;
    if (!checkStatus(api, api->CreateTensorWithDataAsOrtValue(
                              m_impl->memInfo, inputData.data(),
                              inputData.size() * sizeof(float),
                              shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
                              &inputTensor))) {
        return {};
    }

    const char *inNames[1] = {m_impl->inputName.constData()};
    const char *outNames[1] = {m_impl->outputName.constData()};
    OrtValue *outputTensor = nullptr;
    const bool ok = checkStatus(api, api->Run(m_impl->session, nullptr,
                                              inNames, &inputTensor, 1,
                                              outNames, 1, &outputTensor));
    api->ReleaseValue(inputTensor);
    if (!ok || !outputTensor)
        return {};

    OrtTensorTypeAndShapeInfo *info = nullptr;
    size_t count = 0;
    float *outData = nullptr;
    std::vector<float> embed;
    if (checkStatus(api, api->GetTensorTypeAndShape(outputTensor, &info)) &&
        checkStatus(api, api->GetTensorShapeElementCount(info, &count)) &&
        checkStatus(api, api->GetTensorMutableData(outputTensor, reinterpret_cast<void **>(&outData))) &&
        count > 0 && outData) {
        // Use the first embedding vector (512 dims for CLIP ViT-B/32).
        const size_t dim = std::min<size_t>(count, 1024);
        embed.assign(outData, outData + dim);
        double norm = 0.0;
        for (float v : embed)
            norm += static_cast<double>(v) * v;
        norm = std::sqrt(norm);
        if (norm > 1e-8) {
            for (float &v : embed)
                v = static_cast<float>(v / norm);
        }
    }
    if (info)
        api->ReleaseTensorTypeAndShapeInfo(info);
    api->ReleaseValue(outputTensor);
    return embed;
}

double AiVerifier::verifyPair(const QString &pathA, const QString &pathB,
                              const QVector<std::pair<double, double>> &alignedTimestamps) {
    if (!isAvailable() || alignedTimestamps.isEmpty())
        return -1.0;

    double sumCos = 0.0;
    int validPairs = 0;
    for (const auto &pair : alignedTimestamps) {
        const QImage imgA = FfmpegExtractor::extractFrameImage(pathA, pair.first, 224, 224);
        const QImage imgB = FfmpegExtractor::extractFrameImage(pathB, pair.second, 224, 224);
        if (imgA.isNull() || imgB.isNull())
            continue;
        const std::vector<float> embA = embedImage(imgA);
        const std::vector<float> embB = embedImage(imgB);
        if (embA.empty() || embA.size() != embB.size())
            continue;
        double dot = 0.0;
        for (size_t i = 0; i < embA.size(); ++i)
            dot += static_cast<double>(embA[i]) * embB[i];
        sumCos += std::clamp(dot, 0.0, 1.0);
        ++validPairs;
    }

    if (validPairs == 0)
        return -1.0;
    return sumCos / validPairs;
}

#else

struct AiVerifier::Impl {};

AiVerifier::AiVerifier(const QString &modelPath) {
    m_status.modelPath = modelPath.isEmpty() ? defaultModelPath() : modelPath;
    m_status.detail = QStringLiteral("Built without ONNX Runtime headers");
}

AiVerifier::~AiVerifier() = default;

bool AiVerifier::initialize(const QString &) { return false; }

std::vector<float> AiVerifier::embedImage(const QImage &) { return {}; }

double AiVerifier::verifyPair(const QString &, const QString &,
                              const QVector<std::pair<double, double>> &) {
    return -1.0;
}

#endif
