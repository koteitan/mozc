// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "renderer/win32/indicator_window.h"

#include <atlbase.h>
#include <atltypes.h>
#include <atlwin.h>
#include <wil/resource.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "base/const.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/win32/win32_renderer_util.h"

namespace mozc {
namespace renderer {
namespace win32 {

namespace {

using ATL::CWindow;
using ATL::CWindowImpl;
using ATL::CWinTraits;

using ::mozc::commands::Status;
typedef ::mozc::commands::RendererCommand::ApplicationInfo ApplicationInfo;

// 96 DPI is the default DPI in Windows.
constexpr int kDefaultDPI = 96;

// As Discussed in b/2317702, UI windows are disabled by default because it is
// hard for a user to find out what caused the problem than finding that the
// operations seems to be disabled on the UI window when
// SPI_GETACTIVEWINDOWTRACKING is enabled.
// TODO(yukawa): Support mouse operations before we add a GUI feature which
//     requires UI interaction by mouse and/or touch. (b/2954874)
// WS_EX_TRANSPARENT passes mouse clicks through the indicator, which is kept
// shown just below the caret.
typedef CWinTraits<WS_POPUP | WS_DISABLED,
                   WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST |
                       WS_EX_NOACTIVATE | WS_EX_TRANSPARENT>
    IndicatorWindowTraits;

// The indicator is a small asterisk "*" kept shown just below the caret while
// the Japanese input mode (Hiragana or Katakana) is active. Nothing is shown
// in the other modes.
// Size of the asterisk in DIPs.
constexpr double kAsteriskSize = 9.0;
// Width of the strokes of the asterisk in DIPs.
constexpr double kAsteriskStrokeWidth = 1.3;
// Gap between the caret and the asterisk in DIPs.
constexpr double kAsteriskGap = 1.0;
// Color of the asterisk (#e06c75).
constexpr uint8_t kAsteriskRed = 0xe0;
constexpr uint8_t kAsteriskGreen = 0x6c;
constexpr uint8_t kAsteriskBlue = 0x75;

double GetDPIScaling() {
  wil::unique_hdc desktop_dc(::GetDC(nullptr));
  const int dpi_x = ::GetDeviceCaps(desktop_dc.get(), LOGPIXELSX);
  return static_cast<double>(dpi_x) / kDefaultDPI;
}

bool IsJapaneseMode(const Status& status) {
  if (!status.has_activated() || !status.has_mode() || !status.activated()) {
    return false;
  }
  switch (status.mode()) {
    case commands::HIRAGANA:
    case commands::FULL_KATAKANA:
    case commands::HALF_KATAKANA:
      return true;
    default:
      return false;
  }
}

// Returns the distance from (px, py) to the segment from (ax, ay) to (bx, by).
double DistanceToSegment(double px, double py, double ax, double ay, double bx,
                         double by) {
  const double dx = bx - ax;
  const double dy = by - ay;
  const double length2 = dx * dx + dy * dy;
  double t = 0.0;
  if (length2 > 0.0) {
    t = std::clamp(((px - ax) * dx + (py - ay) * dy) / length2, 0.0, 1.0);
  }
  const double qx = ax + t * dx - px;
  const double qy = ay + t * dy - py;
  return std::sqrt(qx * qx + qy * qy);
}

// Returns a 32-bit DIB section of an anti-aliased asterisk with 6 spokes.
// The pixels are in the premultiplied-alpha format, which is expected by
// UpdateLayeredWindow. |size| receives the size of the bitmap.
wil::unique_hbitmap CreateAsteriskBitmap(double dpi_scaling, SIZE* size) {
  // An odd size puts the center at the center of a pixel, which keeps the
  // vertical spoke sharp.
  const int length =
      std::max(3, static_cast<int>(std::lround(kAsteriskSize * dpi_scaling))) |
      1;
  const double half_width =
      std::max(0.5, kAsteriskStrokeWidth * dpi_scaling / 2.0);
  // 1 pixel margin on each side for anti-aliasing.
  const int bitmap_size = length + 2;

  BITMAPINFO info = {};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = bitmap_size;
  info.bmiHeader.biHeight = -bitmap_size;  // top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  wil::unique_hbitmap bitmap(::CreateDIBSection(nullptr, &info, DIB_RGB_COLORS,
                                                &bits, nullptr, 0));
  if (!bitmap || bits == nullptr) {
    return nullptr;
  }

  // The spokes have round caps of |half_width|, so they fit in |length|.
  const double center = bitmap_size / 2.0;
  const double radius = std::max(0.0, length / 2.0 - half_width);
  constexpr double kPi = 3.14159265358979323846;
  // A vertical spoke and two spokes rotated by +-60 degrees from it.
  constexpr double kAngles[] = {kPi / 2.0, kPi / 6.0, kPi * 5.0 / 6.0};
  uint8_t* pixels = static_cast<uint8_t*>(bits);
  for (int y = 0; y < bitmap_size; ++y) {
    for (int x = 0; x < bitmap_size; ++x) {
      const double px = x + 0.5;
      const double py = y + 0.5;
      double distance = bitmap_size;
      for (const double angle : kAngles) {
        const double dx = radius * std::cos(angle);
        const double dy = radius * std::sin(angle);
        distance = std::min(
            distance, DistanceToSegment(px, py, center - dx, center - dy,
                                        center + dx, center + dy));
      }
      const double coverage =
          std::clamp(half_width + 0.5 - distance, 0.0, 1.0);
      const int alpha = static_cast<int>(std::lround(coverage * 255.0));
      uint8_t* pixel = pixels + (y * bitmap_size + x) * 4;
      pixel[0] = static_cast<uint8_t>(kAsteriskBlue * alpha / 255);
      pixel[1] = static_cast<uint8_t>(kAsteriskGreen * alpha / 255);
      pixel[2] = static_cast<uint8_t>(kAsteriskRed * alpha / 255);
      pixel[3] = static_cast<uint8_t>(alpha);
    }
  }
  size->cx = bitmap_size;
  size->cy = bitmap_size;
  return bitmap;
}

}  // namespace

class IndicatorWindow::WindowImpl
    : public CWindowImpl<IndicatorWindow::WindowImpl, CWindow,
                         IndicatorWindowTraits> {
 public:
  DECLARE_WND_CLASS_EX(kIndicatorWindowClassName, 0, COLOR_WINDOW);
  WindowImpl() : dpi_scaling_(GetDPIScaling()) {}
  WindowImpl(const WindowImpl&) = delete;
  WindowImpl& operator=(const WindowImpl&) = delete;

  BEGIN_MSG_MAP(WindowImpl)
  MESSAGE_HANDLER(WM_CREATE, OnCreate)
  MESSAGE_HANDLER(WM_SETTINGCHANGE, OnSettingChange)
  END_MSG_MAP()

  void OnUpdate(const commands::RendererCommand& command,
                LayoutManager* layout_manager, Placement placement) {
    if (!command.has_visible() || !command.visible() ||
        !command.has_application_info() ||
        !command.application_info().has_indicator_info() ||
        !command.application_info().indicator_info().has_status()) {
      HideIndicator();
      return;
    }
    const ApplicationInfo& app_info = command.application_info();
    if (!asterisk_ || !IsJapaneseMode(app_info.indicator_info().status())) {
      HideIndicator();
      return;
    }
    IndicatorWindowLayout indicator_layout;
    bool laid_out = false;
    if (placement == Placement::kBelowCaret &&
        app_info.indicator_info().has_caret()) {
      // Lay out the indicator at the caret instead of the composition target.
      ApplicationInfo caret_app_info = app_info;
      *caret_app_info.mutable_composition_target() =
          app_info.indicator_info().caret();
      laid_out = layout_manager->LayoutIndicatorWindow(caret_app_info,
                                                       &indicator_layout);
    }
    if (!laid_out &&
        !layout_manager->LayoutIndicatorWindow(app_info, &indicator_layout)) {
      HideIndicator();
      return;
    }

    // |window_rect| is a rect of 1 pixel width at the left edge of the
    // character, with the height of the line.
    const RECT& caret = indicator_layout.window_rect;
    const int gap = static_cast<int>(std::lround(kAsteriskGap * dpi_scaling_));
    const CPoint top_left(caret.left, caret.bottom + gap);
    if (IsWindowVisible() && top_left == top_left_) {
      return;
    }
    top_left_ = top_left;
    UpdateWindow();
  }

  void HideIndicator() { ShowWindow(SW_HIDE); }

  bool GetShownRect(RECT* rect) const {
    if (!IsWindowVisible()) {
      return false;
    }
    *rect = CRect(top_left_, asterisk_size_);
    return true;
  }

  void MoveBy(int dx, int dy) {
    if (!IsWindowVisible()) {
      return;
    }
    top_left_.Offset(dx, dy);
    UpdateWindow();
  }

 private:
  void UpdateWindow() {
    wil::unique_hdc dc(::CreateCompatibleDC(nullptr));
    CPoint top_left = top_left_;
    CSize size = asterisk_size_;
    CPoint src_left_top(0, 0);
    BLENDFUNCTION func = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    {
      wil::unique_select_object old_bitmap =
          wil::SelectObject(dc.get(), asterisk_.get());
      ::UpdateLayeredWindow(m_hWnd, nullptr, &top_left, &size, dc.get(),
                            &src_left_top, 0, &func, ULW_ALPHA);
    }
    ShowWindow(SW_SHOWNA);
  }

  LRESULT OnCreate(LPCREATESTRUCT create_struct) {
    EnableOrDisableWindowForWorkaround();
    asterisk_ = CreateAsteriskBitmap(dpi_scaling_, &asterisk_size_);
    return 1;
  }

  void OnSettingChange(UINT flags, LPCTSTR /*lpszSection*/) {
    switch (flags) {
      case SPI_SETACTIVEWINDOWTRACKING:
        EnableOrDisableWindowForWorkaround();
        [[fallthrough]];
      default:
        // We ignore other changes.
        break;
    }
  }

  void EnableOrDisableWindowForWorkaround() {
    // Disable the window if SPI_GETACTIVEWINDOWTRACKING is enabled.
    // See b/2317702 for details.
    // TODO(yukawa): Support mouse operations before we add a GUI feature which
    //   requires UI interaction by mouse and/or touch. (b/2954874)
    BOOL is_tracking_enabled = FALSE;
    if (::SystemParametersInfo(SPI_GETACTIVEWINDOWTRACKING, 0,
                               &is_tracking_enabled, 0)) {
      EnableWindow(!is_tracking_enabled);
    }
  }

  inline LRESULT OnCreate(UINT msg_id, WPARAM wparam, LPARAM lparam,
                          BOOL& handled) {
    return static_cast<LRESULT>(
        OnCreate(reinterpret_cast<LPCREATESTRUCT>(lparam)));
  }
  inline LRESULT OnSettingChange(UINT msg_id, WPARAM wparam, LPARAM lparam,
                                 BOOL& handled) {
    OnSettingChange(static_cast<UINT>(wparam),
                    reinterpret_cast<LPCTSTR>(lparam));
    return 0;
  }

  wil::unique_hbitmap asterisk_;
  CSize asterisk_size_;
  CPoint top_left_;
  double dpi_scaling_;
};

IndicatorWindow::IndicatorWindow() : impl_(new WindowImpl) {}

IndicatorWindow::~IndicatorWindow() { impl_->DestroyWindow(); }

void IndicatorWindow::Initialize() {
  impl_->Create(nullptr);
  impl_->ShowWindow(SW_HIDE);
}

void IndicatorWindow::Destroy() { impl_->DestroyWindow(); }

void IndicatorWindow::OnUpdate(const commands::RendererCommand& command,
                               LayoutManager* layout_manager,
                               Placement placement) {
  impl_->OnUpdate(command, layout_manager, placement);
}

void IndicatorWindow::Hide() { impl_->HideIndicator(); }

void IndicatorWindow::MoveBy(int dx, int dy) { impl_->MoveBy(dx, dy); }

bool IndicatorWindow::GetShownRect(RECT* rect) const {
  return impl_->GetShownRect(rect);
}

}  // namespace win32
}  // namespace renderer
}  // namespace mozc
