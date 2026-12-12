#include "portablelauncher.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <qt_windows.h>
#include <shlobj.h>

namespace {
QByteArray digest(const QByteArray &bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

// Windows accepts PNG frames inside ICO. Keep the small, separately drawn
// sizes instead of letting Explorer downsample the most detailed frame.
QByteArray encodeIcon(const QIcon &icon)
{
    constexpr int sizes[] = {16, 24, 32, 48, 64, 128, 256};
    QByteArray directory, pixels;
    QDataStream out(&directory, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out << quint16(0) << quint16(1) << quint16(std::size(sizes));
    for (const int size : sizes) {
        QBuffer png;
        const auto image = icon.pixmap(QSize(size, size), 1.0).toImage();
        if (image.size() != QSize(size, size) || !png.open(QIODevice::WriteOnly)
            || !image.save(&png, "PNG")) return {};
        const auto side = quint8(size == 256 ? 0 : size);
        out << side << side << quint8(0) << quint8(0) << quint16(1) << quint16(32)
            << quint32(png.size()) << quint32(6 + 16 * std::size(sizes) + pixels.size());
        pixels += png.data();
    }
    return directory + pixels;
}

bool save(const QString &path, const QByteArray &bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QByteArray read(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && file.size() <= 2 * 1024 * 1024 ? file.readAll() : QByteArray();
}

std::wstring native(const QString &path)
{
    return QDir::toNativeSeparators(path).toStdWString();
}

bool makeLink(const QFileInfo &exe, const QString &linkPath, const QString &iconPath,
              const QString &stagedPath)
{
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return {};
    const auto uninitialize = qScopeGuard([hr] { if (SUCCEEDED(hr)) CoUninitialize(); });
    IShellLinkW *link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return {};
    const auto release = qScopeGuard([link] { link->Release(); });
    if (FAILED(link->SetPath(native(exe.absoluteFilePath()).c_str()))
        || FAILED(link->SetRelativePath(native(linkPath).c_str(), 0))
        || FAILED(link->SetWorkingDirectory(native(exe.absolutePath()).c_str()))
        || FAILED(link->SetIconLocation(native(iconPath).c_str(), 0))) return {};
    IPersistFile *file = nullptr;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(&file)))) return {};
    const auto close = qScopeGuard([file] { file->Release(); });
    return SUCCEEDED(file->Save(native(stagedPath).c_str(), FALSE));
}
}

bool PortableLauncher::sync(const QString &executable, const QIcon &icon)
{
    const QFileInfo exe(executable);
    if (!exe.isFile() || icon.isNull()) return false;
    const auto link = exe.dir().filePath(QStringLiteral("启动 %1.lnk").arg(exe.completeBaseName()));
    const auto cache = exe.dir().filePath("data/appearance");
    const auto state = QDir(cache).filePath("launcher.sha256");
    const auto previous = read(state).split('\n');
    // QFileInfo can resolve .lnk to its target, even for existence checks.
    const auto destination = native(link);
    const auto attributes = GetFileAttributesW(destination.c_str());
    const bool exists = attributes != INVALID_FILE_ATTRIBUTES;
    if (!exists && GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    if (exists && ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        || previous.size() != 2 || previous.first() != digest(read(link)))) return false;
    const auto ico = encodeIcon(icon);
    if (ico.isEmpty() || !QDir().mkpath(cache)) return false;
    const auto iconPath = QDir(cache).filePath(QString::fromLatin1(digest(ico)) + ".ico");
    if (read(iconPath) != ico && !save(iconPath, ico)) return false;
    const auto key = digest(exe.absoluteFilePath().toUtf8() + '\0' + iconPath.toUtf8());
    if (exists && previous.last() == key) return true;
    QTemporaryDir staging(QDir(cache).filePath(".link-XXXXXX"));
    const auto path = staging.filePath("launcher.lnk");
    if (!staging.isValid() || !makeLink(exe, link, iconPath, path)) return false;
    const auto bytes = read(path);
    // Replace the shortcut itself, never follow its target via QSaveFile.
    if (bytes.isEmpty() || (exists && previous.first() != digest(read(link)))
        || !MoveFileExW(native(path).c_str(), destination.c_str(), exists ? MOVEFILE_REPLACE_EXISTING : 0)
        || !save(state, digest(bytes) + '\n' + key)) return false;
    SHChangeNotify(exists ? SHCNE_UPDATEITEM : SHCNE_CREATE,
                   SHCNF_PATHW | SHCNF_FLUSHNOWAIT, destination.c_str(), nullptr);
    return true;
}
