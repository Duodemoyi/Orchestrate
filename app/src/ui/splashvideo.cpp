#include "splashmedia.h"

#ifdef Q_OS_WIN
#include <QDeadlineTimer>
#include <QtEndian>
#include <qt_windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <cstring>
#include <utility>

namespace {
using Microsoft::WRL::ComPtr;
constexpr DWORD Video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
constexpr LONGLONG TicksPerMs = 10000; // Media Foundation presentation times use 100 ns units.

// Media Foundation is optional on Windows N. Do not link its DLLs at load time:
// the rest of the application (including GIF playback) must run without them.
class SystemModule {
public:
    explicit SystemModule(LPCWSTR name) : handle_(LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {}
    ~SystemModule() { if (handle_) FreeLibrary(handle_); }
    SystemModule(const SystemModule &) = delete;
    SystemModule &operator=(const SystemModule &) = delete;

    template<class T> T get(const char *name) const
    {
        FARPROC proc = handle_ ? GetProcAddress(handle_, name) : nullptr;
        T result = nullptr;
        static_assert(sizeof(result) == sizeof(proc));
        std::memcpy(&result, &proc, sizeof(result));
        return result;
    }
private:
    HMODULE handle_;
};

struct MediaFoundation {
    // The project's MinGW headers do not declare MFCreateMFByteStreamOnStream.
    using WrapStream = HRESULT (WINAPI *)(IStream *, IMFByteStream **);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SystemModule platform{L"mfplat.dll"}, readers{L"mfreadwrite.dll"};
    const decltype(&MFStartup) startup = platform.get<decltype(&MFStartup)>("MFStartup");
    const decltype(&MFShutdown) shutdown = platform.get<decltype(&MFShutdown)>("MFShutdown");
    const decltype(&MFCreateAttributes) attributes = platform.get<decltype(&MFCreateAttributes)>("MFCreateAttributes");
    const decltype(&MFCreateMediaType) mediaType = platform.get<decltype(&MFCreateMediaType)>("MFCreateMediaType");
    const WrapStream wrap = platform.get<WrapStream>("MFCreateMFByteStreamOnStream");
    const decltype(&MFCreateSourceReaderFromByteStream) reader =
        readers.get<decltype(&MFCreateSourceReaderFromByteStream)>("MFCreateSourceReaderFromByteStream");
    const bool ready = SUCCEEDED(com) && startup && shutdown && attributes && mediaType && wrap && reader
        && SUCCEEDED(startup(MF_VERSION, MFSTARTUP_FULL));
    ~MediaFoundation()
    {
        if (ready) shutdown();
        if (SUCCEEDED(com)) CoUninitialize();
    }
};

bool dimensions(IMFMediaType *type, QSize &size)
{
    UINT32 width = 0, height = 0;
    if (FAILED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &width, &height))
        || !width || !height || width > 1920 || height > 1920) return false;
    size = QSize(int(width), int(height));
    return true;
}

bool configure(IMFSourceReader *reader, IMFMediaType *output, QSize &size)
{
    ComPtr<IMFMediaType> input;
    GUID codec{};
    UINT32 rate = 0, divisor = 0;
    if (FAILED(reader->GetNativeMediaType(Video, 0, &input))
        || FAILED(input->GetGUID(MF_MT_SUBTYPE, &codec)) || codec != MFVideoFormat_H264
        || !dimensions(input.Get(), size) || qMin(size.width(), size.height()) > 1080
        || FAILED(MFGetAttributeRatio(input.Get(), MF_MT_FRAME_RATE, &rate, &divisor))
        || !rate || !divisor || rate > quint64(SplashMedia::VideoFpsLimit) * divisor) return false;

    PROPVARIANT duration{};
    const bool valid = SUCCEEDED(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE,
                                                                 MF_PD_DURATION, &duration))
        && duration.vt == VT_UI8 && duration.uhVal.QuadPart > 0
        && duration.uhVal.QuadPart <= SplashMedia::DurationLimitMs * TicksPerMs;
    PropVariantClear(&duration);
    if (!valid) return false;

    return SUCCEEDED(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE))
        && SUCCEEDED(reader->SetStreamSelection(Video, TRUE))
        && SUCCEEDED(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video))
        && SUCCEEDED(output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32))
        && SUCCEEDED(reader->SetCurrentMediaType(Video, nullptr, output));
}

bool outputStride(IMFSourceReader *reader, const QSize &size, LONG &stride, int &rows)
{
    ComPtr<IMFMediaType> actual;
    GUID subtype{};
    QSize decoded;
    if (FAILED(reader->GetCurrentMediaType(Video, &actual))
        || FAILED(actual->GetGUID(MF_MT_SUBTYPE, &subtype)) || subtype != MFVideoFormat_RGB32
        || !dimensions(actual.Get(), decoded)) return false;
    // An H.264 output surface can include macroblock padding (e.g. 1080 -> 1088).
    const auto aligned = [](int value, int visible) { return value == visible || value == ((visible + 15) & ~15); };
    if (!aligned(decoded.width(), size.width()) || !aligned(decoded.height(), size.height())) return false;
    rows = decoded.height();
    UINT32 pitch = 0;
    stride = SUCCEEDED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE, &pitch)) ? LONG(pitch) : -decoded.width() * 4;
    return qAbs(qint64(stride)) >= decoded.width() * 4;
}

QImage copyFrame(IMFSample *sample, const QSize &size, LONG stride, int rows)
{
    ComPtr<IMFMediaBuffer> buffer;
    if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) return {};
    QImage image(size, QImage::Format_RGB32);
    if (image.isNull()) return {};
    BYTE *data = nullptr;
    DWORD length = 0;
    if (FAILED(buffer->Lock(&data, nullptr, &length))) return {};
    const auto pitch = qAbs(qint64(stride));
    if (pitch * rows <= length) {
        const auto *top = stride < 0 ? data + (rows - 1) * pitch : data;
        // MFVideoFormat_RGB32 is BGRX. Qt RGB32 requires 0xffRRGGBB, and the
        // expanded Windows caption composites the actual high byte as alpha.
        for (int y = 0; y < size.height(); ++y) {
            const auto *src = top + y * qint64(stride);
            auto *dst = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < size.width(); ++x)
                dst[x] = qFromUnaligned<QRgb>(src + 4 * x) | 0xff000000u;
        }
    } else {
        image = {};
    }
    buffer->Unlock();
    return image;
}
} // namespace
#endif

bool SplashMedia::decodeVideo(const QByteArray &bytes, const FrameSink &sink)
{
#ifdef Q_OS_WIN
    if (bytes.size() < 16 || bytes.size() > VideoLimit || bytes.sliced(4, 4) != "ftyp") return false;
    // Decode exactly the checked bytes, never resolve a filename or open a network URL.
    // The frame sink can block while the player presents earlier frames.
    QDeadlineTimer deadline(DurationLimitMs + 3000);
    MediaFoundation mf;
    if (!mf.ready) return false;
    ComPtr<IStream> memory;
    memory.Attach(SHCreateMemStream(reinterpret_cast<const BYTE *>(bytes.constData()), UINT(bytes.size())));
    ComPtr<IMFByteStream> stream;
    ComPtr<IMFAttributes> options;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> output;
    QSize size;
    LONG stride = 0;
    int rows = 0;
    if (!memory || FAILED(mf.wrap(memory.Get(), &stream)) || FAILED(mf.attributes(&options, 1))
        || FAILED(options->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE))
        || FAILED(mf.reader(stream.Get(), options.Get(), &reader)) || FAILED(mf.mediaType(&output))
        || !configure(reader.Get(), output.Get(), size) || !outputStride(reader.Get(), size, stride, rows)) return false;

    LONGLONG first = 0, previous = -1;
    int count = 0;
    // Allow a bounded number of type changes, stream ticks and the final EOS.
    for (int packets = 0; packets < VideoFrameLimit + 20 && !deadline.hasExpired(); ++packets) {
        ComPtr<IMFSample> sample;
        DWORD flags = 0;
        LONGLONG pts = 0, duration = 0;
        if (FAILED(reader->ReadSample(Video, 0, nullptr, &flags, &pts, &sample))
            || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED))) return false;
        // H.264 decoders may revise the stride with the very first sample.
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && !outputStride(reader.Get(), size, stride, rows))
            return false;
        if (sample) {
            if (!count) first = pts;
            if (++count > VideoFrameLimit || pts < 0 || pts <= previous || pts - first >= DurationLimitMs * TicksPerMs
                || FAILED(sample->GetSampleDuration(&duration)) || duration <= 0
                || duration > DurationLimitMs * TicksPerMs - (pts - first) + 1) return false;
            previous = pts;
            auto frame = copyFrame(sample.Get(), size, stride, rows);
            const int start = int((pts - first) / TicksPerMs);
            const int end = int((pts - first + duration + TicksPerMs / 2) / TicksPerMs);
            if (frame.isNull() || end <= start || (sink && !sink(std::move(frame), start, end))) return false;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) return count > 0;
    }
#else
    Q_UNUSED(bytes);
    Q_UNUSED(sink);
#endif
    return false;
}
