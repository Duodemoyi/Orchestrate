// One request per process. The MinGW SDK has no Windows.Media.Ocr projection.
// Use the public WinRT ABI from Windows.winmd (Windows.Media.Ocr,
// Windows.Graphics.Imaging, Windows.Globalization and Windows.Storage.Streams).
#include <windows.h>
#include <roapi.h>
#include <robuffer.h>
#include <asyncinfo.h>
#include <wrl/client.h>
#include <winstring.h>
#include <QByteArray>
#include <QRegularExpression>
#include <QtEndian>
#include <cstdio>
#include <fcntl.h>
#include <io.h>

namespace {
using Microsoft::WRL::ComPtr;
using Windows::Storage::Streams::IBufferByteAccess;

// Only the prefixes used here are declared. The slots follow the Windows metadata order.
struct Buffer : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Capacity(UINT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Length(UINT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetLength(UINT32) = 0;
};
struct BufferFactory : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Create(UINT32, Buffer **) = 0;
};
struct BitmapStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Copy(IInspectable *, IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE Convert(IInspectable *, int, IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE ConvertWithAlpha(IInspectable *, int, int, IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateCopyFromBuffer(Buffer *, int, int, int, IInspectable **) = 0;
};
template<class T> struct View : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32, T **) = 0;
    virtual HRESULT STDMETHODCALLTYPE Size(UINT32 *) = 0;
};
struct Language : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Tag(HSTRING *) = 0;
};
struct Line : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Words(IInspectable **) = 0;
    virtual HRESULT STDMETHODCALLTYPE Text(HSTRING *) = 0;
};
struct Result : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Lines(View<Line> **) = 0;
};
struct Recognition : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE SetCompleted(IUnknown *) = 0;
    virtual HRESULT STDMETHODCALLTYPE CompletedHandler(IUnknown **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(Result **) = 0;
};
struct Engine : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE RecognizeAsync(IInspectable *, Recognition **) = 0;
};
struct EngineStatics : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE MaxDimension(UINT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Available(View<Language> **) = 0;
    virtual HRESULT STDMETHODCALLTYPE Supported(Language *, boolean *) = 0;
    virtual HRESULT STDMETHODCALLTYPE FromLanguage(Language *, Engine **) = 0;
    virtual HRESULT STDMETHODCALLTYPE FromProfile(Engine **) = 0;
};

constexpr IID BufferId{0x71af914d,0xc10f,0x484b,{0xbc,0x50,0x14,0xbc,0x62,0x3b,0x3a,0x27}};
constexpr IID BitmapId{0xdf0385db,0x672f,0x4a9d,{0x80,0x6e,0xc2,0x44,0x2f,0x34,0x3e,0x86}};
constexpr IID OcrId{0x5bffa85a,0x3384,0x3540,{0x99,0x40,0x69,0x91,0x20,0xd4,0x28,0xa8}};

void check(HRESULT hr)
{
    if (FAILED(hr)) throw hr;
}

struct StringHandle {
    HSTRING value{};
    ~StringHandle() { WindowsDeleteString(value); }
    QString text() const {
        UINT32 size = 0;
        const auto chars = WindowsGetStringRawBuffer(value, &size);
        return QString::fromWCharArray(chars, size);
    }
};

template<class T> ComPtr<T> factory(const wchar_t *name, const IID &iid)
{
    StringHandle key;
    check(WindowsCreateString(name, UINT32(wcslen(name)), &key.value));
    ComPtr<T> result;
    check(RoGetActivationFactory(key.value, iid, reinterpret_cast<void **>(result.GetAddressOf())));
    return result;
}

ComPtr<Engine> selectEngine(EngineStatics *api)
{
    ComPtr<View<Language>> languages;
    check(api->Available(&languages));
    UINT32 count = 0;
    check(languages->Size(&count));
    ComPtr<Language> selected;
    int best = 3;
    for (UINT32 i = 0; i < qMin(count, 256u); ++i) {
        ComPtr<Language> language;
        check(languages->GetAt(i, &language));
        StringHandle tag;
        check(language->Tag(&tag.value));
        const auto name = tag.text().toLower();
        const int rank = name.startsWith("zh-hans") ? 0 : name.startsWith("zh") ? 1 : name.startsWith("en") ? 2 : 3;
        if (rank < best) { selected = language; best = rank; }
    }
    ComPtr<Engine> engine;
    if (selected) check(api->FromLanguage(selected.Get(), &engine));
    if (!engine) check(api->FromProfile(&engine));
    return engine;
}

QString normalize(QString line)
{
    static const QRegularExpression spaces([] {
        const QString han = R"([\x{3400}-\x{4dbf}\x{4e00}-\x{9fff}\x{f900}-\x{faff}])";
        const QString punct = R"([\x{3000}-\x{303f}\x{ff01}-\x{ff0f}\x{ff1a}-\x{ff20}\x{ff3b}-\x{ff40}\x{ff5b}-\x{ff65}])";
        return QString(R"((?<=%1) +(?=%1|[—‘’“”…\d:;,!?%)\]}])|(?<=[—‘’“”…\d(\[{]) +(?=%1)|(?<=%2) +| +(?=%2))").arg(han, punct);
    }());
    return line.remove(spaces);
}

int run()
{
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    quint32 dims[2];
    if (fread(dims, 1, sizeof dims, stdin) != sizeof dims) return 3;
    const auto width = qFromLittleEndian(dims[0]), height = qFromLittleEndian(dims[1]);
    if (!width || !height || width > 2600 || height > 2600) return 3;
    const auto size = width * height * 4;
    auto buffers = factory<BufferFactory>(L"Windows.Storage.Streams.Buffer", BufferId);
    ComPtr<Buffer> buffer;
    check(buffers->Create(size, &buffer));
    ComPtr<IBufferByteAccess> access;
    check(buffer.As(&access));
    BYTE *pixels = nullptr;
    check(access->Buffer(&pixels));
    if (!pixels || fread(pixels, 1, size, stdin) != size) return 3;
    check(buffer->SetLength(size));
    auto api = factory<EngineStatics>(L"Windows.Media.Ocr.OcrEngine", OcrId);
    UINT32 limit = 0;
    check(api->MaxDimension(&limit));
    if (width > limit || height > limit) return 3;
    auto engine = selectEngine(api.Get());
    if (!engine) return 2;
    auto bitmaps = factory<BitmapStatics>(L"Windows.Graphics.Imaging.SoftwareBitmap", BitmapId);
    constexpr int Bgra8 = 87;
    ComPtr<IInspectable> bitmap;
    check(bitmaps->CreateCopyFromBuffer(buffer.Get(), Bgra8, int(width), int(height), &bitmap));
    ComPtr<Recognition> op;
    check(engine->RecognizeAsync(bitmap.Get(), &op));
    ComPtr<IAsyncInfo> info;
    check(op.As(&info));
    const auto deadline = GetTickCount64() + 25000;
    for (;;) {
        AsyncStatus status{};
        check(info->get_Status(&status));
        if (status == Completed) break;
        if (status != Started) return 1;
        if (GetTickCount64() >= deadline) { info->Cancel(); return 4; }
        Sleep(10);
    }
    ComPtr<Result> result;
    check(op->GetResults(&result));
    ComPtr<View<Line>> lines;
    check(result->Lines(&lines));
    UINT32 count = 0;
    check(lines->Size(&count));
    if (count > 10000) return 1;
    QByteArray output;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<Line> line;
        check(lines->GetAt(i, &line));
        StringHandle text;
        check(line->Text(&text.value));
        if (i) output.append('\n');
        output.append(normalize(text.text()).toUtf8());
        if (output.size() > 1024 * 1024) return 1;
    }
    return fwrite(output.data(), 1, size_t(output.size()), stdout) == size_t(output.size()) ? 0 : 1;
}
}

int main()
{
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return 1;
    int code = 1;
    try { code = run(); }
    catch (HRESULT hr) { fprintf(stderr, "Windows OCR HRESULT 0x%08lx\n", static_cast<unsigned long>(hr)); }
    catch (...) { code = 1; }
    RoUninitialize();
    return code;
}
