#include "PreviewHandler.h"
#include "Render/WaveformBitmapRenderer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace wpv::shell {
PreviewTheme PreviewTheme::Read() noexcept {
  PreviewTheme theme;
  theme.window = GetSysColor(COLOR_WINDOW);
  theme.windowText = GetSysColor(COLOR_WINDOWTEXT);
  HIGHCONTRASTW contrast{};
  contrast.cbSize = sizeof(contrast);
  theme.highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
                       (contrast.dwFlags & HCF_HIGHCONTRASTON);
  if (!theme.highContrast) {
    theme.darkApps = PrefersDark([](const wchar_t* name) noexcept {
      constexpr auto key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
      DWORD value = 0, size = sizeof(value);
      return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS
          ? value : MAXDWORD;
    });
  }
  return theme;
}

namespace {
int luminance(COLORREF color) noexcept {
  return (GetRValue(color) * 30 + GetGValue(color) * 59 + GetBValue(color) * 11) / 100;
}
}

PreviewTheme::Colors PreviewTheme::resolve(COLORREF hostBackground, COLORREF hostText) const noexcept {
  if (highContrast) return {window, windowText};
  auto background = hostBackground == CLR_INVALID ? window : hostBackground;
  // In dark Explorer the host can still send the legacy white window and
  // black text. Preserve genuinely customized backgrounds, including tints.
  const bool neutralWhite = GetRValue(background) >= 240 && GetRValue(background) == GetGValue(background) &&
                            GetGValue(background) == GetBValue(background);
  if (darkApps && (hostBackground == CLR_INVALID || background == window || neutralWhite)) {
    background = RGB(32, 32, 32);
  }
  const auto lightness = luminance(background);
  const auto text = hostText != CLR_INVALID && std::abs(luminance(hostText) - lightness) > 96
      ? hostText : lightness < 128 ? RGB(244, 246, 249) : RGB(25, 33, 45);
  return {background, text};
}

namespace {
struct Layout {
  RECT client{}, title{}, wave{}, transport{}, button{}, details{};
  RECT plot{}, clock{};
  int dpi;
  bool subtitle, ruler;
  int px(int value) const noexcept { return MulDiv(value, dpi, 96); }
  LONG cursor(double elapsed, double total) const noexcept {
    const double ratio = total > 0 ? std::clamp(elapsed / total, 0.0, 1.0) : 0;
    return plot.left + static_cast<LONG>(ratio * (plot.right - plot.left - 1));
  }

  explicit Layout(HWND window) noexcept : dpi(GetDpiForWindow(window)) {
    if (!dpi) dpi = 96;
    GetClientRect(window, &client);
    const LONG height = client.bottom;
    const bool compact = height < px(255);
    const bool narrow = client.right < px(240);
    const LONG margin = px(compact || narrow ? 10 : client.right < px(350) ? 16 : 20);
    const LONG gap = px(compact ? 8 : narrow ? 10 : 16);
    const LONG right = std::max(margin, client.right - margin);
    const LONG width = right - margin;
    const LONG barHeight = px(compact || narrow ? 32 : 36);
    subtitle = height >= px(212);
    const LONG header = height < px(110) ? 0 : px(subtitle ? 44 : 24);
    title = {margin, margin, right, margin + header};
    const LONG top = title.bottom + (header ? gap : 0);
    const LONG remaining = height - top - margin - barHeight - gap;
    // Keep playback accessible at all heights. Details collapse as a group.
    const LONG rows = gap + px(width < px(246) ? 83 : 67);
    const bool showDetails = remaining >= rows + px(66) && subtitle;
    const LONG waveHeight = std::clamp<LONG>(remaining - (showDetails ? rows : 0), 0, px(290));
    wave = {margin, top, right, top + waveHeight};
    ruler = waveHeight >= px(110) && width >= px(165);
    plot = wave;
    InflateRect(&plot, -px(narrow ? 8 : 13), -px(10));
    if (ruler) plot.bottom -= px(22);
    const LONG barTop = wave.bottom + (waveHeight ? gap : 0);
    transport = {margin, barTop, right, std::min(height, barTop + barHeight)};
    button = transport;
    button.right = std::min(right, margin + px(width >= px(224) ? 96 : 63));
    clock = transport;
    clock.left = std::min(right, button.right + px(5));
    if (showDetails) details = {margin, transport.bottom + gap, right, height - margin};
  }
};

COLORREF blend(COLORREF a, COLORREF b, int percent) noexcept {
  auto mix = [percent](int x, int y) { return (x * (100 - percent) + y * percent) / 100; };
  return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

struct Palette {
  COLORREF background, text, secondary, panel, rule, accent, onAccent;
  Palette(const PreviewTheme& theme, COLORREF bg, COLORREF fg) noexcept {
    const auto colors = theme.resolve(bg, fg);
    background = colors.background;
    text = colors.text;
    if (theme.highContrast) {
      panel = background;
      secondary = rule = accent = text;
      onAccent = background;
      return;
    }
    const bool dark = luminance(background) < 128;
    secondary = blend(background, text, 71);
    accent = dark ? RGB(117, 194, 255) : RGB(13, 95, 190);
    panel = blend(background, accent, dark ? 9 : 5);
    rule = blend(background, text, dark ? 19 : 13);
    onAccent = dark ? RGB(9, 29, 48) : RGB(255, 255, 255);
  }
};

struct SavedDC {
  HDC dc;
  int state;
  explicit SavedDC(HDC target) : dc(target), state(SaveDC(dc)) { SetBkMode(dc, TRANSPARENT); }
  ~SavedDC() { if (state) RestoreDC(dc, state); }
};

struct Font {
  HFONT handle;
  Font(LOGFONTW base, int pixels, LONG weight) noexcept {
    if (!base.lfFaceName[0]) {
      wcscpy_s(base.lfFaceName, L"Segoe UI");
      base.lfQuality = CLEARTYPE_QUALITY;
    }
    base.lfHeight = -pixels;
    base.lfWidth = 0;
    base.lfWeight = weight;
    handle = CreateFontIndirectW(&base);
  }
  ~Font() { if (handle) DeleteObject(handle); }
};
void label(HDC dc, const Font& font, COLORREF color, RECT rect, const wchar_t* text, UINT flags = DT_LEFT) {
  if (IsRectEmpty(&rect)) return;
  const auto old = SelectObject(dc, font.handle);
  SetTextColor(dc, color);
  DrawTextW(dc, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS | flags);
  if (old) SelectObject(dc, old);
}
void fill(HDC dc, RECT rect, COLORREF color, int radius = 0) noexcept {
  if (IsRectEmpty(&rect)) return;
  SetDCBrushColor(dc, color);
  if (radius) {
    const auto oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    const auto oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    RoundRect(dc, rect.left, rect.top, rect.right + 1, rect.bottom + 1, radius * 2, radius * 2);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
  } else FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

struct Duration {
  wchar_t text[40]{};
  explicit Duration(double seconds) {
    const auto ms = static_cast<long long>(seconds * 1000.0 + 0.5);
    swprintf_s(text, L"%lld:%02lld.%03lld", ms / 60000, ms / 1000 % 60, ms % 1000);
  }
};

std::wstring sampleRate(unsigned hz) {
  std::wstring rate = std::to_wstring(hz / 1000);
  if (hz % 1000) {
    rate += L"." + std::to_wstring(1000 + hz % 1000).substr(1);
    while (rate.back() == L'0') rate.pop_back();
  }
  return rate + L" kHz";
}
std::wstring frameCount(unsigned long long count) {
  auto text = std::to_wstring(count);
  for (auto i = text.size(); i > 3; i -= 3) text.insert(i - 3, 1, L'\u2009');
  return text;
}

void paintWave(HDC dc, const Layout& layout, const Palette& palette, const audio::WaveformData& data,
               const LOGFONTW& base, double seconds) {
  fill(dc, layout.wave, palette.panel, layout.px(10));
  const RECT rect = layout.plot;
  if (IsRectEmpty(&rect) || data.points.empty()) return;
  const LONG width = rect.right - rect.left;
  const LONG height = rect.bottom - rect.top;
  const LONG middle = rect.top + height / 2;
  fill(dc, {rect.left, middle, rect.right, middle + 1}, palette.rule);
  const int intervals = width >= layout.px(270) ? 4 : 2;
  for (int i = 1; i < intervals; ++i) {
    const LONG x = rect.left + (width - 1) * i / intervals;
    fill(dc, {x, rect.top, x + 1, rect.bottom}, palette.rule);
  }
  if (layout.ruler && seconds >= 0.01) {
    const Font captionFont(base, layout.px(11), FW_NORMAL);
    const LONG half = width / (2 * intervals);
    for (int i = 0; i <= intervals; ++i) {
      const LONG x = rect.left + (width - 1) * i / intervals;
      const double t = seconds * i / intervals;
      wchar_t tick[32]{};
      if (seconds < 1) swprintf_s(tick, L"%.0f ms", t * 1000.0);
      else if (seconds < 60) swprintf_s(tick, L"%.*f s", t == std::floor(t) ? 0 : seconds < 4 ? 2 : 1, t);
      else {
        const auto secs = static_cast<long long>(std::round(t));
        swprintf_s(tick, L"%lld:%02lld", secs / 60, secs % 60);
      }
      RECT box{std::max(rect.left, x - half), rect.bottom + layout.px(4),
               std::min(rect.right, x + half), layout.wave.bottom - layout.px(4)};
      label(dc, captionFont, palette.secondary, box, tick, !i ? DT_LEFT : i == intervals ? DT_RIGHT : DT_CENTER);
    }
  }
  // Aggregate every source bin covered by each pixel. This preserves even
  // single-sample transients when Explorer narrows the preview.
  const auto toY = [&](float amplitude) {
    return rect.top + static_cast<LONG>(std::lround((1.0 - amplitude) * (height - 1) * 0.5));
  };
  const auto old = SelectObject(dc, GetStockObject(DC_PEN));
  SetDCPenColor(dc, palette.accent);
  for (LONG x = rect.left; x < rect.right; ++x) {
    const auto point = audio::WaveformBitmapRenderer::Column(data, x - rect.left, width);
    MoveToEx(dc, x, toY(point.max), nullptr);
    LineTo(dc, x, toY(point.min) + 1);
  }
  SelectObject(dc, old);
}
} // namespace

HRESULT PreviewHandler::SetBackgroundColor(COLORREF color) {
  background_ = color;
  Refresh();
  return S_OK;
}
HRESULT PreviewHandler::SetTextColor(COLORREF color) {
  textColor_ = color;
  Refresh();
  return S_OK;
}
HRESULT PreviewHandler::SetFont(const LOGFONTW* font) {
  if (!font) return E_POINTER;
  font_ = *font;
  font_.lfFaceName[LF_FACESIZE - 1] = 0;
  Refresh();
  return S_OK;
}

void PreviewHandler::Refresh() noexcept {
  surface_.reset();
  if (!previewWindow_) return;
  if (playButton_) {
    const Layout layout(previewWindow_);
    const RECT& rect = layout.button;
    if (CanPlayAudio() && !IsRectEmpty(&rect)) {
      SetWindowTextW(playButton_, audioLoading_ ? L"Cancel" : isPlaying_ ? L"Stop" : deviceError_ ? L"Retry" : L"Play");
      SetWindowPos(playButton_, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                   SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
      InvalidateRect(playButton_, nullptr, FALSE);
    } else ShowWindow(playButton_, SW_HIDE);
  }
  InvalidateRect(previewWindow_, nullptr, FALSE);
}

bool PreviewHandler::Surface::create(HDC output, RECT rect) noexcept {
  // At 32 bpp cap the back buffer at 8 MiB. Fall back to the destination DC
  // if the shell supplies an unusually large pane or GDI runs out of handles.
  if (IsRectEmpty(&rect) || LONGLONG(rect.right) * rect.bottom > 2048 * 1024) return false;
  image = CreateCompatibleBitmap(output, rect.right, rect.bottom);
  if (image) dc = CreateCompatibleDC(output);
  if (dc) original = SelectObject(dc, image);
  if (!original) { reset(); return false; }
  bounds = rect;
  return true;
}

void PreviewHandler::Surface::reset() noexcept {
  if (original) SelectObject(dc, original);
  if (dc) DeleteDC(dc);
  if (image) DeleteObject(image);
  dc = nullptr;
  image = nullptr;
  original = nullptr;
}

void PreviewHandler::InvalidateProgress(double previous) noexcept {
  const Layout layout(previewWindow_);
  InvalidateRect(previewWindow_, &layout.clock, FALSE);
  if (IsRectEmpty(&layout.plot)) return;
  for (const auto time : {previous, elapsed_}) {
    const auto x = layout.cursor(time, metadata_.durationSeconds);
    RECT region{x - layout.px(6), layout.plot.top, x + layout.px(6), layout.plot.bottom};
    InvalidateRect(previewWindow_, &region, FALSE);
  }
}

void PreviewHandler::Paint(HDC target) {
  if (!target) return;
  const Layout layout(previewWindow_);
  const Palette palette(theme_, background_, textColor_);
  const bool reuse = isPlaying_ && surface_.dc && EqualRect(&surface_.bounds, &layout.client);
  if (!reuse) {
    surface_.reset();
    surface_.create(target, layout.client);
  }
  const auto dc = surface_.dc ? surface_.dc : target;
  {
    SavedDC state(dc);
    if (!reuse) PaintStatic(dc);
    if (hasMetadata_ && !audioLoading_ && !deviceError_ && !audioUnavailable_) {
      RECT clock = CanPlayAudio() ? layout.clock : layout.transport;
      const int width = clock.right - clock.left;
      const Font timer(font_, layout.px(14), FW_SEMIBOLD);
      const Font total(font_, layout.px(13), FW_NORMAL);
      const auto seconds = metadata_.durationSeconds;
      fill(dc, clock, palette.background);
      if (CanPlayAudio() && width >= layout.px(seconds >= 6000 ? 176 : 150)) {
        RECT end = clock;
        const auto split = layout.px(seconds >= 6000 ? 83 : 67);
        end.left = end.right - split;
        label(dc, total, palette.secondary, end, Duration(seconds).text, DT_RIGHT);
        end.right = end.left + layout.px(10);
        label(dc, total, palette.secondary, end, L"/", DT_CENTER);
        clock.right = end.left - layout.px(5);
        label(dc, timer, isPlaying_ ? palette.accent : palette.text, clock, Duration(elapsed_).text, DT_RIGHT);
      } else {
        label(dc, timer, palette.text, clock, Duration(isPlaying_ ? elapsed_ : seconds).text, DT_RIGHT);
        if (!enableAudio_ && width >= layout.px(190)) {
          clock.right -= layout.px(95);
          label(dc, total, palette.secondary, clock, L"Playback off");
        }
      }
    }
  }
  if (surface_.dc) {
    BitBlt(target, 0, 0, layout.client.right, layout.client.bottom, dc, 0, 0, SRCCOPY);
    // Idle panes retain no bitmap or device context.
    if (!isPlaying_) surface_.reset();
  }
  if (isPlaying_ && elapsed_ > 0 && !IsRectEmpty(&layout.plot)) {
    SavedDC state(target);
    const auto x = layout.cursor(elapsed_, metadata_.durationSeconds);
    const auto y = layout.plot.top;
    const auto half = layout.px(4);
    fill(target, {x - 1, y, x + layout.px(1), layout.plot.bottom}, palette.text);
    const POINT marker[] = {{x - half, y}, {x + half + 1, y}, {x, y + half + 1}};
    SelectObject(target, GetStockObject(NULL_PEN));
    SelectObject(target, GetStockObject(DC_BRUSH));
    SetDCBrushColor(target, palette.text);
    Polygon(target, marker, 3);
  }
}

void PreviewHandler::PaintStatic(HDC dc) {
  const Layout layout(previewWindow_);
  const Palette palette(theme_, background_, textColor_);
  fill(dc, layout.client, palette.background);
  const LONG width = layout.title.right - layout.title.left;
  const auto px = [&](int n) { return layout.px(n); };
  const Font title(font_, px(width < px(230) ? 16 : 18), FW_SEMIBOLD);
  const Font normal(font_, px(13), FW_NORMAL);
  const Font value(font_, px(14), FW_SEMIBOLD);
  auto heading = layout.title;
  if (hasMetadata_ && layout.subtitle) {
    if (width >= px(240)) {
      const LONG y = heading.top + px(22);
      fill(dc, {heading.left, y - px(19), heading.left + px(38), y + px(19)}, palette.panel, px(10));
      const int heights[] = {4, 8, 12, 6, 3};
      for (int i = 0; i < 5; ++i) {
        const auto x = heading.left + px(8 + 5 * i);
        const auto h = px(heights[i]);
        fill(dc, {x, y - h, x + px(3), y + h}, palette.accent, px(1));
      }
      heading.left += px(50);
    }
    RECT sub = heading;
    sub.top += px(24);
    heading.bottom = sub.top;
    std::wstring description(metadata_.codec.begin(), metadata_.codec.end());
    description += L"  \u00b7  ";
    description += metadata_.channels == 1 ? L"Mono" : metadata_.channels == 2 ? L"Stereo"
                    : std::to_wstring(metadata_.channels) + L" channels";
    label(dc, normal, palette.secondary, sub, description.c_str());
  }
  label(dc, title, palette.text, heading, displayName_.empty() ? L"Audio preview" : displayName_.c_str());

  if (!hasMetadata_) {
    RECT status = layout.wave;
    status.bottom = std::max(status.bottom, layout.transport.bottom);
    fill(dc, status, palette.panel, px(7));
    InflateRect(&status, -px(10), -px(8));
    if (IsRectEmpty(&status)) return;
    if (loading_) label(dc, normal, palette.secondary, status, L"Loading preview\u2026", DT_CENTER);
    else {
      RECT reason = status;
      reason.top += px(24);
      status.bottom = std::min(status.bottom, reason.top);
      label(dc, value, palette.text, status, L"Preview unavailable");
      if (!IsRectEmpty(&reason)) {
        const auto old = SelectObject(dc, normal.handle);
        ::SetTextColor(dc, palette.secondary);
        DrawTextW(dc, displayText_.empty() ? L"Could not open this audio file." : displayText_.c_str(),
                  -1, &reason, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX);
        if (old) SelectObject(dc, old);
      }
    }
    return;
  }
  paintWave(dc, layout, palette, waveform_, font_, metadata_.durationSeconds);
  if (audioLoading_ || deviceError_ || audioUnavailable_) {
    const auto* message = audioLoading_ ? L"Preparing audio\u2026" : deviceError_ ? L"Audio device unavailable"
                        : displayText_.empty() ? L"Playback unavailable" : displayText_.c_str();
    label(dc, normal, palette.secondary, CanPlayAudio() ? layout.clock : layout.transport, message, DT_RIGHT);
  }

  RECT area = layout.details;
  if (IsRectEmpty(&area)) return;
  fill(dc, {area.left, area.top, area.right, area.top + 1}, palette.rule);
  struct Entry { const wchar_t* name; std::wstring text; };
  const Entry fields[] = {
    {L"Sample rate", sampleRate(metadata_.sampleRate)},
    {L"Bit depth", std::to_wstring(metadata_.bitDepth) + L"-bit"},
    {L"Frames", frameCount(metadata_.frameCount)}
  };
  if (width < px(246)) {
    const Font captionFont(font_, px(12), FW_NORMAL);
    area.top += px(8);
    for (const auto& field : fields) {
      RECT cell{area.left, area.top, area.left + px(65), area.top + px(24)};
      label(dc, captionFont, palette.secondary, cell, field.name);
      cell.left = cell.right;
      cell.right = area.right;
      label(dc, normal, palette.text, cell, field.text.c_str(), DT_RIGHT);
      area.top += px(24);
    }
  } else {
    area.top += px(13);
    for (int i = 0; i < 3; ++i) {
      const LONG left = area.left + width * i / 3;
      const LONG right = area.left + width * (i + 1) / 3;
      RECT cell{left, area.top, right, area.top + px(19)};
      const auto align = !i ? DT_LEFT : i == 1 ? DT_CENTER : DT_RIGHT;
      label(dc, normal, palette.secondary, cell, fields[i].name, align);
      cell.top = cell.bottom;
      cell.bottom += px(22);
      label(dc, value, palette.text, cell, fields[i].text.c_str(), align);
    }
  }
}

void PreviewHandler::PaintTransport(const DRAWITEMSTRUCT& item) noexcept {
  const Layout layout(previewWindow_);
  const Palette palette(theme_, background_, textColor_);
  const auto px = [&](int n) { return layout.px(n); };
  const Font font(font_, px(13), FW_SEMIBOLD);
  const auto dc = item.hDC;
  const int saved = SaveDC(dc);
  SetBkMode(dc, TRANSPARENT);
  const RECT bounds = item.rcItem;
  fill(dc, bounds, palette.background);
  const COLORREF color = (item.itemState & ODS_SELECTED) ? blend(palette.accent, palette.text, 22) : palette.accent;
  fill(dc, bounds, color, px(8));
  wchar_t text[32]{};
  GetWindowTextW(item.hwndItem, text, static_cast<int>(std::size(text)));
  RECT caption = bounds;
  if (bounds.right >= px(82) && !audioLoading_ && !deviceError_) {
    const LONG x = px(22);
    const LONG y = bounds.bottom / 2;
    const LONG h = px(5);
    if (isPlaying_) fill(dc, {x, y - h, x + h * 2, y + h}, palette.onAccent);
    else {
      const POINT triangle[] = {{x, y - h - 1}, {x + px(10), y}, {x, y + h + 1}};
      SelectObject(dc, GetStockObject(NULL_PEN));
      SelectObject(dc, GetStockObject(DC_BRUSH));
      SetDCBrushColor(dc, palette.onAccent);
      Polygon(dc, triangle, 3);
    }
    caption.left += px(16);
  }
  label(dc, font, palette.onAccent, caption, text, DT_CENTER);
  if (item.itemState & ODS_FOCUS) {
    RECT focus = bounds;
    InflateRect(&focus, -px(3), -px(3));
    DrawFocusRect(dc, &focus);
  }
  if (saved) RestoreDC(dc, saved);
}
} // namespace wpv::shell
