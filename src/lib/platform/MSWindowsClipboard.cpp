/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2012 - 2016 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2002 Chris Schoeneman
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "platform/MSWindowsClipboard.h"

#include "base/Log.h"
#include "deskflow/Clipboard.h"
#include "deskflow/ClipboardMedia.h"
#include "platform/MSWindowsClipboardBitmapConverter.h"
#include "platform/MSWindowsClipboardFacade.h"
#include "platform/MSWindowsClipboardFiles.h"
#include "platform/MSWindowsClipboardHTMLConverter.h"
#include "platform/MSWindowsClipboardUTF16Converter.h"

#include <QCoreApplication>
#include <QScopeGuard>
#include <atomic>
#include <cstring>
#include <mutex>

namespace {

using Format = IClipboard::Format;

std::atomic<HWND> offerWindow = nullptr;

std::mutex pasteMutex;
uint32_t pasteOffer = 0;
ULONGLONG pasteDeadline = 0;
DWORD pasteProcess = 0;

void resetPasteIntent(uint32_t offer)
{
  const std::scoped_lock lock(pasteMutex);
  pasteOffer = offer;
  pasteDeadline = 0;
  pasteProcess = 0;
}

bool takePasteIntent(uint32_t offer)
{
  const std::scoped_lock lock(pasteMutex);
  if (offer != pasteOffer || pasteDeadline == 0 || GetTickCount64() > pasteDeadline) {
    return false;
  }
  // A reader can open the clipboard without a window. Bound readers must
  // belong to the process that received the shortcut.
  if (const HWND reader = GetOpenClipboardWindow(); reader != nullptr && pasteProcess != 0) {
    DWORD process = 0;
    GetWindowThreadProcessId(reader, &process);
    if (process != pasteProcess) {
      return false;
    }
  }
  pasteDeadline = 0;
  return true;
}

class ClipboardOwner : public QObject
{
public:
  explicit ClipboardOwner(QObject *parent) : QObject(parent)
  {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"DeskflowClipboardPaste";
    windowClass.lpfnWndProc = windowProc;
    RegisterClassW(&windowClass);
    m_window = CreateWindowExW(
        WS_EX_TOOLWINDOW, windowClass.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, instance, this
    );
    offerWindow = m_window;
  }

  ~ClipboardOwner() override
  {
    if (m_window) {
      DestroyWindow(m_window);
    }
    offerWindow = nullptr;
    resetPasteIntent(0);
  }

  void publish(ClipboardOffer offer, DWORD sequence, const std::string &text, const std::string &html,
               const std::shared_ptr<ClipboardPasteEndpoint> &endpoint)
  {
    if (!m_window || !endpoint->active()) {
      return;
    }
    MSWindowsClipboard clipboard(m_window, GetClipboardOwner() == m_window ? std::nullopt : std::optional(sequence));
    if (!clipboard.open(0)) {
      return;
    }
    const auto close = qScopeGuard([&] { clipboard.close(); });
    if (!clipboard.empty()) {
      return;
    }
    m_offer = offer;
    resetPasteIntent(offer.token);
    m_endpoint = endpoint;
    m_content.reset();
    m_fileStorage.reset();
    clipboard.add(Format::Text, text);
    clipboard.add(Format::HTML, html);
    clipboard.advertise(offer);
  }

private:
  static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
  {
    if (message == WM_NCCREATE) {
      const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lParam);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto *owner = reinterpret_cast<ClipboardOwner *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (owner && message == WM_RENDERFORMAT) {
      owner->render(static_cast<UINT>(wParam));
      return 0;
    }
    if (owner && message == WM_DESTROYCLIPBOARD) {
      owner->m_offer = {};
      resetPasteIntent(0);
      owner->m_endpoint.reset();
      owner->m_content.reset();
      owner->m_fileStorage.reset();
      return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
  }

  void render(UINT nativeFormat)
  {
    LOG_DEBUG("rendering requested clipboard format %u", nativeFormat);
    if (m_offer.token == 0 || !m_endpoint) {
      return;
    }
    if (!m_content) {
      if (!takePasteIntent(m_offer.token)) {
        return;
      }
      const auto media = m_endpoint->fetch(m_offer.token);
      if (!media) {
        return;
      }
      m_content = std::make_unique<Clipboard>();
      if (!media->images.empty()) {
        m_content->unmarshall(media->images, 0);
      }
      m_content->setLocalFilePaths(media->paths);
      m_fileStorage = media->directory;
    }
    if (nativeFormat == CF_HDROP) {
      if (auto *data = MSWindowsClipboardFiles::handleFromPaths(m_content->localFilePaths())) {
        if (SetClipboardData(CF_HDROP, data)) {
          retainClipboardFiles(m_fileStorage);
        } else {
          GlobalFree(data);
        }
      }
      return;
    }
    MSWindowsClipboard clipboard(m_window);
    clipboard.render(nativeFormat, *m_content);
  }

  HWND m_window = nullptr;
  ClipboardOffer m_offer;
  std::shared_ptr<ClipboardPasteEndpoint> m_endpoint;
  std::shared_ptr<const QTemporaryDir> m_fileStorage;
  std::unique_ptr<Clipboard> m_content;
};

bool isEncodedImage(Format format)
{
  return format >= Format::PNG && format <= Format::SVG;
}

class WindowsImageConverter final : public IMSWindowsClipboardConverter
{
public:
  WindowsImageConverter(UINT nativeFormat, Format format) : m_nativeFormat(nativeFormat), m_format(format)
  {
  }

  WindowsImageConverter(const wchar_t *name, Format format)
      : WindowsImageConverter(RegisterClipboardFormatW(name), format)
  {
  }

  Format getFormat() const override
  {
    return m_format;
  }

  UINT getWin32Format() const override
  {
    return m_nativeFormat;
  }

  HANDLE fromIClipboard(const std::string &data) const override
  {
    if (m_nativeFormat == 0) {
      return nullptr;
    }
    const HGLOBAL block = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, data.size());
    if (block == nullptr) {
      return nullptr;
    }
    void *target = GlobalLock(block);
    if (target == nullptr) {
      GlobalFree(block);
      return nullptr;
    }
    std::memcpy(target, data.data(), data.size());
    GlobalUnlock(block);
    return block;
  }

  std::string toIClipboard(HANDLE data) const override
  {
    const auto *source = static_cast<const char *>(GlobalLock(data));
    if (source == nullptr) {
      return {};
    }
    const auto unlock = qScopeGuard([data] { GlobalUnlock(data); });
    return std::string(source, GlobalSize(data));
  }

private:
  UINT m_nativeFormat;
  Format m_format;
};

} // namespace

void MSWindowsClipboard::installOffer(
    const IClipboard *source, ClipboardOffer offer, std::shared_ptr<ClipboardPasteEndpoint> endpoint
)
{
  if (!source->open(source->getTime())) {
    return;
  }
  auto text = source->get(Format::Text);
  auto html = source->get(Format::HTML);
  source->close();
  auto *app = QCoreApplication::instance();
  const DWORD sequence = GetClipboardSequenceNumber();
  QMetaObject::invokeMethod(app, [app, sequence, offer, text = std::move(text), html = std::move(html), endpoint] {
    static auto *owner = new ClipboardOwner(app);
    owner->publish(offer, sequence, text, html, endpoint);
  }, Qt::QueuedConnection);
}

bool MSWindowsClipboard::ownsOffer()
{
  const HWND window = offerWindow.load();
  return window != nullptr && GetClipboardOwner() == window;
}

void MSWindowsClipboard::notifyPasteShortcut()
{
  constexpr ULONGLONG pasteWindowMs = 2000;
  const std::scoped_lock lock(pasteMutex);
  if (pasteOffer != 0 && ownsOffer()) {
    pasteProcess = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pasteProcess);
    pasteDeadline = GetTickCount64() + pasteWindowMs;
  }
}

void MSWindowsClipboard::advertise(ClipboardOffer offer) const
{
  if (offer.has(Format::Files)) {
    SetClipboardData(CF_HDROP, nullptr);
  }
  for (const auto *converter : m_converters) {
    const UINT nativeFormat = converter->getWin32Format();
    if (nativeFormat != 0 && offer.has(converter->getFormat())) {
      SetClipboardData(nativeFormat, nullptr);
    }
  }
}

void MSWindowsClipboard::render(UINT nativeFormat, const Clipboard &content) const
{
  for (const auto *converter : m_converters) {
    if (converter->getWin32Format() == nativeFormat) {
      content.open(0);
      const auto bytes = content.get(converter->getFormat());
      content.close();
      if (auto *data = bytes.empty() ? nullptr : converter->fromIClipboard(bytes)) {
        m_facade->write(data, nativeFormat);
      }
      break;
    }
  }
}

//
// MSWindowsClipboard
//

MSWindowsClipboard::MSWindowsClipboard(HWND window, std::optional<DWORD> expectedSequence, bool readFilePaths)
    : m_window(window),
      m_expectedSequence(expectedSequence),
      m_readFilePaths(readFilePaths),
      m_time(0),
      m_facade(new MSWindowsClipboardFacade()),
      m_deleteFacade(true)
{
  // add converters, most desired first
  m_converters.push_back(new MSWindowsClipboardUTF16Converter);
  m_converters.push_back(new MSWindowsClipboardBitmapConverter);
  m_converters.push_back(new MSWindowsClipboardHTMLConverter);
  m_converters.push_back(new WindowsImageConverter(L"PNG", Format::PNG));
  m_converters.push_back(new WindowsImageConverter(L"image/png", Format::PNG));
  m_converters.push_back(new WindowsImageConverter(L"JFIF", Format::JPEG));
  m_converters.push_back(new WindowsImageConverter(L"image/jpeg", Format::JPEG));
  m_converters.push_back(new WindowsImageConverter(L"GIF", Format::GIF));
  m_converters.push_back(new WindowsImageConverter(L"image/gif", Format::GIF));
  m_converters.push_back(new WindowsImageConverter(CF_TIFF, Format::TIFF));
  m_converters.push_back(new WindowsImageConverter(L"image/tiff", Format::TIFF));
  m_converters.push_back(new WindowsImageConverter(L"WebP", Format::WebP));
  m_converters.push_back(new WindowsImageConverter(L"image/webp", Format::WebP));
  m_converters.push_back(new WindowsImageConverter(L"image/svg+xml", Format::SVG));
}

MSWindowsClipboard::~MSWindowsClipboard()
{
  clearConverters();

  // dependency injection causes confusion over ownership, so we need
  // logic to decide whether or not we delete the facade. there must
  // be a more elegant way of doing this.
  if (m_deleteFacade)
    delete m_facade;
}

void MSWindowsClipboard::setFacade(IMSWindowsClipboardFacade &facade)
{
  delete m_facade;
  m_facade = &facade;
  m_deleteFacade = false;
}

bool MSWindowsClipboard::emptyUnowned()
{
  LOG_DEBUG("empty clipboard");

  // empty the clipboard (and take ownership)
  if (!EmptyClipboard()) {
    // unable to cause this in integ tests, but this error has never
    // actually been reported by users.
    LOG_WARN("failed to grab clipboard");
    return false;
  }

  return true;
}

bool MSWindowsClipboard::empty()
{
  if (!emptyUnowned()) {
    return false;
  }

  // mark clipboard as being owned by deskflow
  HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, 1);
  if (nullptr == SetClipboardData(getOwnershipFormat(), data)) {
    LOG_WARN("failed to set clipboard data");
    GlobalFree(data);
    return false;
  }

  return true;
}

void MSWindowsClipboard::add(Format format, const std::string &data)
{
  // exit early if there is no data to prevent spurious "failed to convert clipboard data" errors
  if (data.empty()) {
    LOG_DEBUG("not adding 0 bytes to clipboard format: %d", format);
    return;
  }
  bool isSucceeded = false;
  // convert data to win32 form
  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    IMSWindowsClipboardConverter *converter = *index;

    // skip converters for other formats
    if (converter->getFormat() == format) {
      HANDLE win32Data = converter->fromIClipboard(data);
      if (win32Data != nullptr) {
        LOG_DEBUG("add %d bytes to clipboard format: %d", data.size(), format);
        m_facade->write(win32Data, converter->getWin32Format());
        isSucceeded = true;
        if (!isEncodedImage(format)) {
          break;
        }
      } else {
        LOG_DEBUG("failed to convert clipboard data to platform format");
      }
    }
  }

  if (!isSucceeded) {
    LOG_DEBUG("missed clipboard data convert for format: %d", format);
  }
}

bool MSWindowsClipboard::open(Time time) const
{
  LOG_DEBUG("open clipboard");

  // The clipboard is a global mutex on Windows. We aren't always going to
  // get the lock on the first try, so try a few times before giving up.
  // Based on Chromium's ScopedClipboard::Acquire() retry loop.
  static const int kMaxRetries = 5;
  static const int kRetryDelayMs = 5;

  for (int i = 0; i < kMaxRetries; ++i) {
    if (OpenClipboard(m_window)) {
      const DWORD sequence = GetClipboardSequenceNumber();
      if (m_expectedSequence && sequence != *m_expectedSequence) {
        CloseClipboard();
        return false;
      }
      std::scoped_lock lock{m_mutex};
      m_time = time;
      m_sequenceRange = {sequence, 0};
      return true;
    }

    if (i < kMaxRetries - 1) {
      LOG_DEBUG("failed to open clipboard (attempt %d/%d, error=%d), retrying", i + 1, kMaxRetries, GetLastError());
      Sleep(kRetryDelayMs);
    }
  }

  LOG_WARN("failed to open clipboard after %d attempts: %d", kMaxRetries, GetLastError());
  return false;
}

void MSWindowsClipboard::close() const
{
  LOG_DEBUG("close clipboard");
  {
    std::scoped_lock lock{m_mutex};
    m_sequenceRange.second = GetClipboardSequenceNumber();
  }
  CloseClipboard();
}

IClipboard::Time MSWindowsClipboard::getTime() const
{
  std::scoped_lock lock{m_mutex};
  return m_time;
}

std::pair<DWORD, DWORD> MSWindowsClipboard::sequenceRange() const
{
  std::scoped_lock lock{m_mutex};
  return m_sequenceRange;
}

bool MSWindowsClipboard::has(Format format) const
{
  for (ConverterList::const_iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    IMSWindowsClipboardConverter *converter = *index;
    if (converter->getFormat() == format) {
      if (IsClipboardFormatAvailable(converter->getWin32Format())) {
        return true;
      }
    }
  }
  return false;
}

std::string MSWindowsClipboard::get(Format format) const
{
  for (const auto *converter : m_converters) {
    const auto nativeFormat = converter->getWin32Format();
    if (converter->getFormat() != format || !IsClipboardFormatAvailable(nativeFormat)) {
      continue;
    }
    if (const auto nativeData = GetClipboardData(nativeFormat); nativeData != nullptr) {
      auto data = converter->toIClipboard(nativeData);
      if (!data.empty()) {
        return data;
      }
    }
  }
  return {};
}

QList<QString> MSWindowsClipboard::localFilePaths() const
{
  if (!m_readFilePaths || !IsClipboardFormatAvailable(CF_HDROP)) {
    return {};
  }
  return MSWindowsClipboardFiles::pathsFromHandle(GetClipboardData(CF_HDROP));
}

void MSWindowsClipboard::clearConverters()
{
  for (ConverterList::iterator index = m_converters.begin(); index != m_converters.end(); ++index) {
    delete *index;
  }
  m_converters.clear();
}

bool MSWindowsClipboard::isOwnedByDeskflow()
{
  return (IsClipboardFormatAvailable(getOwnershipFormat()) != 0);
}

UINT MSWindowsClipboard::getOwnershipFormat()
{
  static const auto format = RegisterClipboardFormatW(L"Deskflow Ownership");
  return format;
}
