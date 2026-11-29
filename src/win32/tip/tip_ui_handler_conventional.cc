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

#include "win32/tip/tip_ui_handler_conventional.h"

#include <msctf.h>
#include <wil/com.h>
// clang-format off
#include <windows.h>
#include <imm.h>
// clang-format on

#include <cstddef>
#include <string>
#include <utility>

#include "absl/log/check.h"
#include "absl/strings/string_view.h"
#include "base/strings/unicode.h"
#include "base/util.h"
#include "base/win32/com.h"
#include "base/win32/wide_char.h"
#include "base/win32/win_util.h"
#include "protocol/candidate_window.pb.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/win32/win32_renderer_client.h"
#include "win32/base/input_state.h"
#include "win32/tip/tip_composition_util.h"
#include "win32/tip/tip_dll_module.h"
#include "win32/tip/tip_input_mode_manager.h"
#include "win32/tip/tip_private_context.h"
#include "win32/tip/tip_range_util.h"
#include "win32/tip/tip_status.h"
#include "win32/tip/tip_text_service.h"
#include "win32/tip/tip_thread_context.h"
#include "win32/tip/tip_ui_element_manager.h"

namespace mozc {
namespace win32 {
namespace tsf {
namespace {

using ::mozc::commands::Preedit;
using ::mozc::renderer::win32::Win32RendererClient;
using Segment = ::mozc::commands::Preedit_Segment;
using Annotation = ::mozc::commands::Preedit_Segment::Annotation;
using IndicatorInfo = ::mozc::commands::RendererCommand_IndicatorInfo;
using RendererCommand = ::mozc::commands::RendererCommand;
using ApplicationInfo = ::mozc::commands::RendererCommand::ApplicationInfo;

size_t GetTargetPos(const commands::Output& output) {
  if (!output.has_candidate_window() ||
      !output.candidate_window().has_category()) {
    return 0;
  }
  switch (output.candidate_window().category()) {
    case commands::PREDICTION:
    case commands::SUGGESTION:
      return 0;
    case commands::CONVERSION: {
      const Preedit& preedit = output.preedit();
      size_t offset = 0;
      for (int i = 0; i < preedit.segment_size(); ++i) {
        const Segment& segment = preedit.segment(i);
        const Annotation& annotation = segment.annotation();
        if (annotation == Segment::HIGHLIGHT) {
          return offset;
        }
        offset += WideCharsLen(segment.value());
      }
      return offset;
    }
    default:
      return 0;
  }
}

// Returns true if |context| does not accept text input, such as the context
// which Chrome focuses while no text field is focused. No UI is shown there.
bool IsTextInputDisabled(ITfContext* context) {
  return TipStatus::IsDisabledContext(context) ||
         TipStatus::IsEmptyContext(context);
}

// Hides all the UI elements of the renderer.
void HideRenderer() {
  RendererCommand command;
  command.set_type(RendererCommand::UPDATE);
  command.set_visible(false);
  Win32RendererClient::OnUpdated(command);
}

bool FillVisibility(ITfUIElementMgr* ui_element_manager,
                    TipPrivateContext* private_context,
                    RendererCommand* command) {
  command->set_visible(false);

  if (private_context == nullptr) {
    return false;
  }

  const bool show_suggest_window =
      private_context->GetUiElementManager()->IsVisible(
          ui_element_manager, TipUiElementManager::kSuggestWindow);
  const bool show_candidate_window =
      private_context->GetUiElementManager()->IsVisible(
          ui_element_manager, TipUiElementManager::kCandidateWindow);

  const commands::Output& output = private_context->last_output();

  bool suggest_window_visible = false;
  bool candidate_window_visible = false;

  // Check if suggest window and candidate window are actually visible.
  if (output.has_candidate_window() &&
      output.candidate_window().has_category()) {
    switch (output.candidate_window().category()) {
      case commands::SUGGESTION:
        suggest_window_visible = show_suggest_window;
        break;
      case commands::CONVERSION:
      case commands::PREDICTION:
        candidate_window_visible = show_candidate_window;
        break;
      default:
        // do nothing.
        break;
    }
  }

  if (candidate_window_visible || suggest_window_visible) {
    command->set_visible(true);
  }

  ApplicationInfo* app_info = command->mutable_application_info();

  int visibility = ApplicationInfo::ShowUIDefault;
  if (show_candidate_window) {
    // Note that |ApplicationInfo::ShowCandidateWindow| represents that the
    // application does not mind the IME showing its own candidate window.
    // This bit does not mean that |command| requires the suggest window.
    visibility |= ApplicationInfo::ShowCandidateWindow;
  }
  if (show_suggest_window) {
    // Note that |ApplicationInfo::ShowCandidateWindow| represents that the
    // application does not mind the IME showing its own candidate window.
    // This bit does not mean that |command| requires the suggest window.
    visibility |= ApplicationInfo::ShowSuggestWindow;
  }
  app_info->set_ui_visibilities(visibility);

  return true;
}

bool FillWindowHandle(ITfContext* context, ApplicationInfo* app_info) {
  wil::com_ptr_nothrow<ITfContextView> context_view;
  if (FAILED(context->GetActiveView(&context_view)) || !context_view) {
    return false;
  }

  HWND window_handle = nullptr;
  if (FAILED(context_view->GetWnd(&window_handle))) {
    return false;
  }
  app_info->set_target_window_handle(
      WinUtil::EncodeWindowHandle(window_handle));
  return true;
}

wil::com_ptr_nothrow<ITfRange> GetCompositionRange(ITfContext* context,
                                                   TfEditCookie read_cookie) {
  wil::com_ptr_nothrow<ITfCompositionView> composition_view =
      TipCompositionUtil::GetCompositionView(context, read_cookie);
  if (!composition_view) {
    return nullptr;
  }

  wil::com_ptr_nothrow<ITfRange> composition_range;
  if (FAILED(composition_view->GetRange(&composition_range))) {
    return nullptr;
  }
  return composition_range;
}

wil::com_ptr_nothrow<ITfRange> GetSelectionRange(ITfContext* context,
                                                 TfEditCookie read_cookie) {
  wil::com_ptr_nothrow<ITfRange> selection_range;
  TfActiveSelEnd sel_end = TF_AE_NONE;
  if (FAILED(TipRangeUtil::GetDefaultSelection(context, read_cookie,
                                               &selection_range, &sel_end))) {
    return nullptr;
  }
  return selection_range;
}

// Fills |position| with the position of the character at |target_pos| from
// the start of |range|. Sets |no_layout| to true and returns true without
// filling |position| if the layout is not available. |text_rect| receives the
// rect of the character unless it is nullptr.
bool FillCharPositionInRange(ITfContext* context, TfEditCookie read_cookie,
                             ITfRange* range, size_t target_pos,
                             RendererCommand::CharacterPosition* position,
                             bool* no_layout, RECT* text_rect_out) {
  *no_layout = false;
  wil::com_ptr_nothrow<ITfRange> target_range;
  if (FAILED(range->Clone(&target_range))) {
    return false;
  }
  if (!target_range) {
    return false;
  }

  LONG shifted = 0;
  if (FAILED(target_range->Collapse(read_cookie, TF_ANCHOR_START))) {
    return false;
  }
  if (FAILED(target_range->ShiftStart(read_cookie, target_pos, &shifted,
                                      nullptr))) {
    return false;
  }
  if (FAILED(target_range->ShiftEnd(read_cookie, target_pos + 1, &shifted,
                                    nullptr))) {
    return false;
  }

  wil::com_ptr_nothrow<ITfContextView> context_view;
  if (FAILED(context->GetActiveView(&context_view)) || !context_view) {
    return false;
  }

  RECT document_rect = {};
  if (FAILED(context_view->GetScreenExt(&document_rect))) {
    return false;
  }

  RECT text_rect = {};
  bool clipped = false;
  const HRESULT hr =
      TipRangeUtil::GetTextExt(context_view.get(), read_cookie,
                               target_range.get(), &text_rect, &clipped);
  if (hr == TF_E_NOLAYOUT) {
    // This is not a critical error but the layout information is not available.
    *no_layout = true;
    return true;
  }
  if (FAILED(hr)) {
    // Any other errors are unexpected.
    return false;
  }
  if (text_rect_out != nullptr) {
    *text_rect_out = text_rect;
  }

  position->set_position(0);

  bool vertical_writing = false;
  if (SUCCEEDED(TipRangeUtil::IsVerticalWriting(target_range.get(), read_cookie,
                                                &vertical_writing))) {
    position->set_vertical_writing(vertical_writing);
  }

  RendererCommand::Point* point = position->mutable_top_left();
  if (vertical_writing) {
    // [Vertical Writing]
    //    |
    //    +-----< (pt)
    //    |     |
    //    |-----+
    //    | (cLineHeight)
    //    |
    //    |
    //    v
    //   (Base Line)
    point->set_x(text_rect.right);
    point->set_y(text_rect.top);
    position->set_line_height(text_rect.right - text_rect.left);
  } else {
    // [Horizontal Writing]
    //    (pt)
    //     v_____
    //     |     |
    //     |     | (cLineHeight)
    //     |     |
    //   --+-----+---------->  (Base Line)
    point->set_x(text_rect.left);
    point->set_y(text_rect.top);
    position->set_line_height(text_rect.bottom - text_rect.top);
  }

  RendererCommand::Rectangle* area = position->mutable_document_area();
  area->set_left(document_rect.left);
  area->set_top(document_rect.top);
  area->set_right(document_rect.right);
  area->set_bottom(document_rect.bottom);

  return true;
}

// This function updates RendererCommand::CharacterPosition to emulate
// IMM32-based client. Ideally we'd better to define new field for TSF Mozc
// into which the result of ITfContextView::GetTextExt is stored.
// TODO(yukawa): Replace FillCharPosition with new one designed for TSF.
bool FillCharPosition(TipPrivateContext* private_context, ITfContext* context,
                      TfEditCookie read_cookie, bool has_composition,
                      ApplicationInfo* app_info, bool* no_layout) {
  if (private_context == nullptr) {
    return false;
  }
  bool dummy_no_layout = false;
  if (no_layout == nullptr) {
    no_layout = &dummy_no_layout;
  }
  *no_layout = false;

  if (!app_info->has_target_window_handle()) {
    return false;
  }

  (void)WinUtil::DecodeWindowHandle(app_info->target_window_handle());

  wil::com_ptr_nothrow<ITfRange> range =
      has_composition ? GetCompositionRange(context, read_cookie)
                      : GetSelectionRange(context, read_cookie);
  if (!range) {
    return false;
  }

  RendererCommand::CharacterPosition composition_target;
  if (!FillCharPositionInRange(context, read_cookie, range.get(),
                               GetTargetPos(private_context->last_output()),
                               &composition_target, no_layout, nullptr)) {
    return false;
  }
  if (!*no_layout) {
    *app_info->mutable_composition_target() = std::move(composition_target);
  }
  return true;
}

// Returns the number of cells which |text| occupies in a terminal, where a
// full-width character occupies 2 cells.
int GetCellCount(absl::string_view text) {
  int cells = 0;
  for (const char32_t c : Utf8AsChars32(text)) {
    cells += Util::GetFormType(c) == Util::FULL_WIDTH ? 2 : 1;
  }
  return cells;
}

// Returns the width of a cell for a half-width character in |window|, or 0 if
// it is unknown. |start_rect| is the rect of the first character of the
// composition and |line_height| is the height of the line.
int GetCellWidth(HWND window, const RECT& start_rect, int line_height) {
  const auto is_cell_width = [line_height](int width) {
    return 0 < width && width <= line_height;
  };
  // IMM32 applications such as WezTerm set the cell at the terminal cursor as
  // the area which the candidate window excludes.
  if (window != nullptr) {
    const HIMC imc = ::ImmGetContext(window);
    if (imc != nullptr) {
      CANDIDATEFORM form = {};
      const bool excluded = ::ImmGetCandidateWindow(imc, 0, &form) &&
                            form.dwStyle == CFS_EXCLUDE;
      ::ImmReleaseContext(window, imc);
      const int width = form.rcArea.right - form.rcArea.left;
      if (excluded && is_cell_width(width)) {
        return width;
      }
    }
  }
  const int width = start_rect.right - start_rect.left;
  return width > 1 && is_cell_width(width) ? width : 0;
}

// Returns the text of |preedit|.
std::string GetPreeditText(const Preedit& preedit) {
  std::string text;
  for (const Segment& segment : preedit.segment()) {
    text.append(segment.value());
  }
  return text;
}

// Fills |caret| with the position just after the character before the caret
// in the composition and returns true if it is available.
bool FillCaretPositionFromPreviousChar(const commands::Output& output,
                                       ITfContext* context,
                                       TfEditCookie read_cookie,
                                       RendererCommand::CharacterPosition* caret) {
  if (!output.has_preedit() || output.preedit().cursor() == 0) {
    return false;
  }
  wil::com_ptr_nothrow<ITfRange> composition_range =
      GetCompositionRange(context, read_cookie);
  if (!composition_range) {
    return false;
  }
  // |output.preedit().cursor()| is in the unit of UTF-32, while the range is
  // shifted in the unit of UTF-16.
  const size_t cursor = WideCharsLen(Util::Utf8SubString(
      GetPreeditText(output.preedit()), 0, output.preedit().cursor()));
  if (cursor == 0) {
    return false;
  }
  RECT text_rect = {};
  bool no_layout = false;
  if (!FillCharPositionInRange(context, read_cookie, composition_range.get(),
                               cursor - 1, caret, &no_layout, &text_rect) ||
      no_layout || caret->vertical_writing()) {
    return false;
  }
  // The caret is at the right edge of the character before it.
  caret->mutable_top_left()->set_x(text_rect.right);
  return true;
}

// Fills |caret| with the position of the character just after the caret and
// returns true if it is available. While a composition exists, the caret is
// in the composition (at its end while converting).
bool FillCaretPosition(const TipPrivateContext& private_context,
                       ITfContext* context, TfEditCookie read_cookie,
                       HWND window, RendererCommand::CharacterPosition* caret) {
  wil::com_ptr_nothrow<ITfRange> range = GetSelectionRange(context, read_cookie);
  if (!range) {
    return false;
  }
  const commands::Output& output = private_context.last_output();
  bool no_layout = false;
  if (!FillCharPositionInRange(context, read_cookie, range.get(), 0, caret,
                               &no_layout, nullptr) ||
      no_layout) {
    // Some applications report the position only for the characters in the
    // composition. Chromium (e.g. Discord) does not report the position of
    // the character after the composition. In that case, use the character
    // before the caret, which is in the composition.
    caret->Clear();
    return FillCaretPositionFromPreviousChar(output, context, read_cookie,
                                             caret);
  }

  // Some applications report the same position for every character of the
  // composition. Terminals using IMM32, such as WezTerm, report the cell of
  // the terminal cursor, which does not move until the composition is
  // committed. In that case, the caret is estimated from the number of cells
  // which the composition before the caret occupies.
  if (!output.has_preedit() || output.preedit().cursor() == 0 ||
      caret->vertical_writing()) {
    return true;
  }
  wil::com_ptr_nothrow<ITfRange> composition_range =
      GetCompositionRange(context, read_cookie);
  if (!composition_range) {
    return true;
  }
  RendererCommand::CharacterPosition start;
  RECT start_rect = {};
  if (!FillCharPositionInRange(context, read_cookie, composition_range.get(),
                               0, &start, &no_layout, &start_rect) ||
      no_layout) {
    return true;
  }
  if (start.top_left().x() != caret->top_left().x() ||
      start.top_left().y() != caret->top_left().y()) {
    // The application reports the position of each character.
    return true;
  }
  const int cell_width =
      GetCellWidth(window, start_rect, static_cast<int>(start.line_height()));
  if (cell_width == 0) {
    return true;
  }
  const int cells = GetCellCount(Util::Utf8SubString(
      GetPreeditText(output.preedit()), 0, output.preedit().cursor()));
  caret->mutable_top_left()->set_x(start.top_left().x() + cells * cell_width);
  return true;
}

void UpdateCommand(TipTextService* text_service, ITfContext* context,
                   TfEditCookie read_cookie, bool show_indicator,
                   RendererCommand* command, bool* no_layout) {
  command->Clear();
  command->set_type(RendererCommand::UPDATE);

  TipPrivateContext* private_context = text_service->GetPrivateContext(context);
  if (private_context != nullptr) {
    *command->mutable_output() = private_context->last_output();
    private_context->GetUiElementManager()->OnUpdate(text_service, context);
  }

  ApplicationInfo* app_info = command->mutable_application_info();
  app_info->set_input_framework(ApplicationInfo::TSF);
  app_info->set_process_id(::GetCurrentProcessId());
  app_info->set_thread_id(::GetCurrentThreadId());
  app_info->set_receiver_handle(WinUtil::EncodeWindowHandle(
      text_service->renderer_callback_window_handle()));

  auto ui_element_manager =
      ComQuery<ITfUIElementMgr>(text_service->GetThreadManager());
  DCHECK(ui_element_manager);
  FillVisibility(ui_element_manager.get(), private_context, command);
  FillWindowHandle(context, app_info);
  FillCharPosition(private_context, context, read_cookie,
                   command->output().has_preedit(), app_info, no_layout);

  if (private_context != nullptr) {
    const TipInputModeManager* input_mode_manager =
        text_service->GetThreadContext()->GetInputModeManager();
    // The mode indicator is kept shown at the caret in the Japanese input mode
    // unless the context does not accept text input.
    if (show_indicator &&
        private_context->input_behavior().use_mode_indicator &&
        input_mode_manager->IsJapaneseInputMode() &&
        !IsTextInputDisabled(context)) {
      command->set_visible(true);
      IndicatorInfo* info = app_info->mutable_indicator_info();
      info->mutable_status()->set_activated(
          input_mode_manager->GetEffectiveOpenClose());
      info->mutable_status()->set_mode(
          input_mode_manager->GetEffectiveConversionMode());
      // The renderer may show the indicator next to the caret.
      const HWND window =
          app_info->has_target_window_handle()
              ? WinUtil::DecodeWindowHandle(app_info->target_window_handle())
              : nullptr;
      RendererCommand::CharacterPosition caret;
      if (FillCaretPosition(*private_context, context, read_cookie, window,
                            &caret)) {
        *info->mutable_caret() = std::move(caret);
      }
    }
  }

  // Regardless of the value of |command->visible()| here, we should hide
  // all the UI elements whenever the current threads is not focused.
  BOOL thread_focus = FALSE;
  const HRESULT hr =
      text_service->GetThreadManager()->IsThreadFocus(&thread_focus);
  if (SUCCEEDED(hr) && (thread_focus == FALSE)) {
    command->set_visible(false);
  }
}

// This class is an implementation class for the ITfEditSession classes, which
// is an observer for exclusively read the date from the text store.
class UpdateUiEditSessionImpl final : public TipComImplements<ITfEditSession> {
 public:
  // The ITfEditSession interface method.
  // This function is called back by the TSF thread manager when an edit
  // request is granted.
  STDMETHODIMP DoEditSession(TfEditCookie edit_cookie) override {
    RendererCommand command;
    bool no_layout = false;
    UpdateCommand(text_service_.get(), context_.get(), edit_cookie, true,
                  &command, &no_layout);
    if (!no_layout || !command.visible()) {
      Win32RendererClient::OnUpdated(command);
    }
    return S_OK;
  }

  static bool BeginRequest(TipTextService* text_service, ITfContext* context) {
    // When RequestEditSession fails, it does not maintain the reference count.
    // So we need to ensure that AddRef/Release should be called at least once
    // per object.
    wil::com_ptr_nothrow<ITfEditSession> edit_session(
        new UpdateUiEditSessionImpl(text_service, context));

    HRESULT edit_session_result = S_OK;
    const HRESULT result = context->RequestEditSession(
        text_service->GetClientID(), edit_session.get(),
        TF_ES_ASYNCDONTCARE | TF_ES_READ, &edit_session_result);
    return SUCCEEDED(result);
  }

 private:
  UpdateUiEditSessionImpl(wil::com_ptr_nothrow<TipTextService> text_service,
                          wil::com_ptr_nothrow<ITfContext> context)
      : text_service_(std::move(text_service)), context_(std::move(context)) {}

  wil::com_ptr_nothrow<TipTextService> text_service_;
  wil::com_ptr_nothrow<ITfContext> context_;
};

}  // namespace

void TipUiHandlerConventional::OnActivate(TipTextService* text_service) {
  ITfThreadMgr* thread_mgr = text_service->GetThreadManager();
  wil::com_ptr_nothrow<ITfDocumentMgr> document;
  if (FAILED(thread_mgr->GetFocus(&document))) {
    return;
  }
  OnFocusChange(text_service, document.get());
}

void TipUiHandlerConventional::OnDeactivate() {
  Win32RendererClient::OnUIThreadUninitialized();
}

void TipUiHandlerConventional::OnFocusChange(
    TipTextService* text_service, ITfDocumentMgr* focused_document_manager) {
  if (!focused_document_manager) {
    // Empty document. Hide the renderer.
    HideRenderer();
    return;
  }

  wil::com_ptr_nothrow<ITfContext> context;
  if (FAILED(focused_document_manager->GetBase(&context))) {
    return;
  }
  if (!context) {
    return;
  }
  if (IsTextInputDisabled(context.get())) {
    // The focus moved to a context which does not accept text input, e.g.
    // Chrome focuses such a context when a text field loses the focus. Hide
    // the renderer here, since no layout may be available in the context.
    HideRenderer();
    return;
  }
  UpdateUiEditSessionImpl::BeginRequest(text_service, context.get());
}

bool TipUiHandlerConventional::Update(TipTextService* text_service,
                                      ITfContext* context,
                                      TfEditCookie read_cookie,
                                      bool show_indicator) {
  RendererCommand command;
  bool no_layout = false;
  UpdateCommand(text_service, context, read_cookie, show_indicator, &command,
                &no_layout);
  if (!no_layout || !command.visible()) {
    Win32RendererClient::OnUpdated(command);
  }
  return true;
}

bool TipUiHandlerConventional::OnDllProcessAttach(HINSTANCE module_handle,
                                                  bool static_loading) {
  Win32RendererClient::OnModuleLoaded(module_handle);
  return true;
}

void TipUiHandlerConventional::OnDllProcessDetach(HINSTANCE module_handle,
                                                  bool process_shutdown) {
  Win32RendererClient::OnModuleUnloaded();
}

}  // namespace tsf
}  // namespace win32
}  // namespace mozc
