// Copyright (c) 2005, Rodrigo Braz Monteiro
// Copyright (c) 2010, Thomas Goyne <plorkyeran@aegisub.org>
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
//   * Redistributions of source code must retain the above copyright notice,
//     this list of conditions and the following disclaimer.
//   * Redistributions in binary form must reproduce the above copyright notice,
//     this list of conditions and the following disclaimer in the documentation
//     and/or other materials provided with the distribution.
//   * Neither the name of the Aegisub Group nor the names of its contributors
//     may be used to endorse or promote products derived from this software
//     without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// Aegisub Project http://www.aegisub.org/

/// @file subs_edit_box.cpp
/// @brief Main subtitle editing area, including toolbars around the text control
/// @ingroup main_ui

#include "subs_edit_box.h"

#include <wx/filename.h>
#include <wx/stdpaths.h>
#include <wx/wfstream.h>
#include <wx/txtstrm.h>
#ifdef __WXMSW__
#include <commctrl.h>
#endif

#include "ass_dialogue.h"
#include "ass_file.h"
#include "base_grid.h"
#include "command/command.h"
#include "dialog_font_chooser.h"
#include "compat.h"
#include "dialog_style_editor.h"
#include "flyweight_hash.h"
#include "include/aegisub/context.h"
#include "include/aegisub/hotkey.h"
#include "initial_line_state.h"
#include "options.h"
#include "theme.h"
#include "project.h"
#include "selection_controller.h"
#include "subs_edit_ctrl.h"
#include "text_selection_controller.h"
#include "timeedit_ctrl.h"
#include "tooltip_manager.h"
#include "utils.h"
#include "validators.h"

#include <libaegisub/character_count.h>

#include <functional>
#include <cstdarg>
#include <wx/stattext.h>
#include <wx/display.h>
#include <wx/popupwin.h>
#include <algorithm>
#include <unordered_set>

#include <wx/bmpbuttn.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/fontenum.h>
#include <wx/radiobut.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>

namespace {

/// Work around wxGTK's fondness for generating events from ChangeValue
void change_value(wxTextCtrl *ctrl, wxString const& value) {
	if (value != ctrl->GetValue())
		ctrl->ChangeValue(value);
}

/// @brief 重新计算编辑框拟合尺寸，并更新当前最小尺寸约束
void RefreshFittingSize(wxWindow *window) {
	auto *sizer = window->GetSizer();
	if (!sizer)
		return;

	window->SetMinSize(wxDefaultSize);
	window->InvalidateBestSize();
	sizer->Layout();
	sizer->Fit(window);
	window->SetMinSize(window->GetBestSize());
}

wxString new_value([[maybe_unused]] wxComboBox *ctrl, [[maybe_unused]] wxCommandEvent &evt) {
#ifdef __WXGTK__
	return ctrl->GetValue();
#else
	return evt.GetString();
#endif
}

void time_edit_char_hook(wxKeyEvent &event) {
	// Force a modified event on Enter
	if (event.GetKeyCode() == WXK_RETURN) {
		TimeEdit *edit = static_cast<TimeEdit*>(event.GetEventObject());
		edit->SetValue(edit->GetValue());
	}
	else
		event.Skip();
}

// Passing a pointer-to-member directly to a function sometimes does not work
// in VC++ 2015 Update 2, with it instead passing a null pointer
const auto AssDialogue_Actor = &AssDialogue::Actor;
const auto AssDialogue_Effect = &AssDialogue::Effect;
}

#ifdef __WXMSW__

// Alt is Windows' menu-activation key: one tap switches the frame into menu mode, after which
// WM_MOUSEWHEEL is routed to the menu instead of the edit field. While a wheel nudge is armed we
// swallow the Alt key messages at the top-level window so the menu never engages. The physical
// key state is unaffected, so AltDown() in the wheel handler keeps working.
static bool g_nudge_armed = false;
static WNDPROC g_nudge_prev_proc = nullptr;

static LRESULT CALLBACK NudgeTopLevelProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
	if (g_nudge_armed && (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) && wparam == VK_MENU)
		return 0;
	return CallWindowProc(g_nudge_prev_proc, hwnd, msg, wparam, lparam);
}

#endif

/// Small self-painting tooltip: grey panel fill, 1px border, application font.
/// Drawn entirely by itself so it cannot be affected by child-window sizing issues.
class NudgeTipFrame final : public wxFrame {
public:
	NudgeTipFrame(wxWindow *owner)
	: wxFrame(owner, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
	          wxFRAME_NO_TASKBAR | wxBORDER_NONE)
	{
		Bind(wxEVT_PAINT, &NudgeTipFrame::OnPaint, this);
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		// A child window must never take the focus from the field.
		SetCanFocus(false);
	}

	void SetText(wxString const &t) { text = t; Refresh(false); }

	/// 0 = invisible, 255 = fully drawn. A child window cannot be made translucent by the
	/// window manager, so the fade is blended into the panel background while painting.
	/// Window transparency; the layered window does the fading.
	void SetAlpha(int a) { alpha = std::clamp(a, 0, 255); SetTransparent((unsigned char)alpha); }
	int Alpha() const { return alpha; }

	void SetFullOpacity(bool full) {
		text_colour = full ? wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT)
		                  : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE);
		Refresh(false);
	}
	wxString const &Text() const { return text; }

private:
	static wxColour Blend(wxColour const &bg, wxColour const &fg, int a) {
		const int w = std::clamp(a, 0, 255);
		return wxColour(
			(bg.Red() * (255 - w) + fg.Red() * w) / 255,
			(bg.Green() * (255 - w) + fg.Green() * w) / 255,
			(bg.Blue() * (255 - w) + fg.Blue() * w) / 255);
	}

	void OnPaint(wxPaintEvent &) {
		wxPaintDC dc(this);
		const wxSize sz = GetClientSize();

		const wxColour bg = wxSystemSettings::GetColour(wxSYS_COLOUR_BTNFACE);

		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.SetBrush(wxBrush(bg));
		dc.DrawRectangle(0, 0, sz.GetWidth(), sz.GetHeight());

		dc.SetPen(wxPen(border, 1));
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.DrawRectangle(0, 0, sz.GetWidth() - 1, sz.GetHeight() - 1);

		dc.SetFont(GetFont());
		dc.SetTextForeground(text_colour);
		dc.DrawText(text, 6, 3);
	}

	wxString text;
	int alpha = 255;

public:
	wxColour border = wxColour(200, 200, 200);
	wxColour text_colour = wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT);
};


namespace {
	/// Wheel nudge is enabled unless AegiKit.ini says otherwise
	/// Fade duration: 10 steps x 10 ms is about 100 ms
	constexpr int NUDGE_FADE_STEPS = 10;
/// fade runs on a 0..NUDGE_FADE_MAX scale, stepping by NUDGE_FADE_STEP every 10 ms
constexpr int NUDGE_FADE_MAX = 255;
constexpr int NUDGE_FADE_STEP = 32;   // 8 steps x 12 ms ~ 96 ms per direction

	// nudge-log: temporary diagnostics, only written when AEGI_LOG is set
	void NudgeLog(char const *fmt, ...) {
		const char *path = std::getenv("AEGI_LOG");
		if (!path || !*path)
			return;
		if (FILE *f = fopen(path, "a")) {
			va_list args;
			va_start(args, fmt);
			vfprintf(f, fmt, args);
			va_end(args);
			fputc(10, f);
			fclose(f);
		}
	}

	bool WheelAdjustEnabled() {
		return AegiKitOptionBool("wheel_adjust", true);
	}

	/// "<adjust>:" prefix, built from UTF-8 bytes so the string does not depend on the
	/// source file encoding (MSVC would otherwise read it as the ANSI codepage).
	wxString NudgePrefix() {
		return wxString::FromUTF8("\xE8\xB0\x83\xE6\x95\xB4\xEF\xBC\x9A");
	}

	wxString NudgeText(int delta) {
		wxString s = NudgePrefix();
		if (delta > 0)
			s += "+";
		s += wxString::Format("%d", delta);
		return s;
	}

}

bool SubsEditBox::NudgeTargetValid(wxWindow *field) const {
	if (!field)
		return false;
	if (field == layer)
		return true;
	for (auto *ctrl : margin)
		if (field == ctrl)
			return true;
	return field == start_time || field == end_time || field == duration;
}

std::vector<wxWindow *> SubsEditBox::NudgeFieldList() {
	return { static_cast<wxWindow *>(layer),
	         static_cast<wxWindow *>(margin[0]),
	         static_cast<wxWindow *>(margin[1]),
	         static_cast<wxWindow *>(margin[2]),
	         static_cast<wxWindow *>(start_time),
	         static_cast<wxWindow *>(end_time),
	         static_cast<wxWindow *>(duration) };
}

/// Snapshot the whole line the first time one of its fields is touched: nudging the
/// duration moves the end time as well, and both must report the delta against the
/// values the line had before any wheel step.
void SubsEditBox::NudgeEnsureBases() {
	if (!nudge_bases.empty())
		return;
	for (wxWindow *w : NudgeFieldList())
		nudge_bases[w] = NudgeFieldValue(w);
}

int SubsEditBox::NudgeBaseFor(wxWindow *field) {
	auto it = nudge_bases.find(field);
	if (it != nudge_bases.end())
		return it->second;
	const int value = NudgeFieldValue(field);
	nudge_bases[field] = value;
	return value;
}

int SubsEditBox::NudgeFieldValue(wxWindow *field) const {
	// Always read what the user actually sees: the internal state of a time field can
	// briefly lag behind its displayed value (ChangeValue does not raise wxEVT_TEXT),
	// which used to produce absurd deltas such as +447 for a single wheel notch.
	wxString text;
	if (field == layer)
		text = wxString::Format("%d", layer->GetValue());   // wxSpinCtrl::GetValue() is an int
	else
		for (auto *ctrl : margin)
			if (field == ctrl) {
				text = ctrl->GetValue();
				break;
			}

	if (text.empty())
		if (auto *te = dynamic_cast<TimeEdit *>(field))
			text = te->GetValue();

	long v = 0;
	text.ToLong(&v);
	return int(v);
}

void SubsEditBox::NudgeSetValue(wxWindow *field, int value) {
	if (field == layer) {
		layer->SetValue(std::max(0, value));
		return;
	}

	for (auto *ctrl : margin) {
		if (field == ctrl) {
			// Negative margins are meaningful, so only clamp to the field width
			ctrl->SetValue(wxString::Format("%d", std::clamp(value, -9999, 99999)));
			return;
		}
	}

	if (auto *te = dynamic_cast<TimeEdit *>(field)) {
		te->SetFrame(std::max(0, value));
		// ChangeValue() inside SetFrame() does not emit wxEVT_TEXT, so commit explicitly
		if (field == start_time)
			CommitTimes(TIME_START);
		else if (field == end_time)
			CommitTimes(TIME_END);
		else if (field == duration)
			CommitTimes(TIME_DURATION);
	}
}

void SubsEditBox::StartNudge(wxWindow *field) {
#ifdef __WXMSW__
	g_nudge_armed = true;
#endif
	// The field's own tooltip is left completely alone: touching it caused misplaced
	// native hints. Only our own readout is managed here.
	nudge_miss_count = 0;
	nudge_track_timer.Start(120);
	NudgeEnsureBases();
	if (!WheelAdjustEnabled()) {
		StopNudge();
		return;
	}

	// Time fields have nothing to nudge while time mode is active, so keep them clean.
	if (auto *te = dynamic_cast<TimeEdit *>(field)) {
		if (!te->IsByFrame()) {
			StopNudge();
			return;
		}
	}

	// Same field reporting focus again (the tip window can cause focus churn): keep the
	// original reference value, otherwise the delta would always reset to 0.
	if (nudge_target == field) {
		RefreshNudge();
		return;
	}
	nudge_target = field;
	nudge_base = NudgeBaseFor(field);
	NudgeLog("nudge focus base=%d", nudge_base);
	nudge_last = 0;
	nudge_adjusted = false;

	// Nothing to animate any more: the tip is a plain child window.


	RefreshNudge();
}

void SubsEditBox::StopNudge() {
	if (nudge_tooltip_suspended && nudge_tooltip_field) {
		nudge_tooltip_field->SetToolTip(nudge_saved_tooltip);
		nudge_tooltip_field = nullptr;
		nudge_tooltip_suspended = false;
	}
	if (nudge_tip)
		nudge_tip->Hide();
	nudge_target = nullptr;
	nudge_base = 0;
	nudge_last = 0;
}

void SubsEditBox::RefreshNudge() {
	if (!nudge_target || !WheelAdjustEnabled())
		return;
	const int delta = NudgeFieldValue(nudge_target) - nudge_base;
	nudge_last = delta;
	ShowNudgeTip(NudgeText(delta));
}

void SubsEditBox::StartNudgeFade() {
	if (!nudge_fade_bound) {
		nudge_track_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { NudgeTrack(); });
		nudge_fade_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { ApplyNudgeFade(); });
		nudge_fade_bound = true;
	}
	nudge_track_timer.Start(120);

	// Fade towards full opacity (also used to re-show a hidden box).
	nudge_fade_target = NUDGE_FADE_MAX;
	if (!nudge_fade_timer.IsRunning())
		nudge_fade_timer.Start(12);
}

/// Fade the tip out and disarm the target, so a wheel over a field that no longer
/// shows the tip cannot change anything until it is clicked again.
/// Keep the tip glued above its field after the window moved or resized.
void SubsEditBox::ReanchorNudge() {
	// The layout is changing, so the field position is unreliable for a moment: hide the
	// readout instead of chasing the field around (that also keeps us clear of the crashes
	// caused by touching widgets mid-relayout).
	if (nudge_committing || nudge_dismissing)
		return;
	if (!nudge_target)
		return;
	DismissNudge();
}

/// Keep the tip in sync with the real focus state.
/// True only when the tip is shown *and* Windows actually displays it with alpha > 0.
bool SubsEditBox::NudgeTipReallyVisible() {
	// Shown is not enough: the layered window can be shown while its alpha is still 0, which
	// looked exactly like "the tip disappeared" while the wheel still worked.
	if (!nudge_frame || !nudge_frame->IsShown())
		return false;
	auto *tip = static_cast<NudgeTipFrame *>(nudge_frame);
	return tip->Alpha() > 0;
}

void SubsEditBox::NudgeTrack() {
	if (!nudge_target) {
		nudge_track_timer.Stop();
		return;
	}

#ifdef __WXMSW__
	// Alt switches the frame into menu mode, which makes the menu bar the focus target for
	// WM_MOUSEWHEEL without changing the HWND focus. Detect the release and pull the focus
	// back to the field so plain wheeling keeps working without another click.
	{
		const bool alt_now = (::GetKeyState(VK_MENU) & 0x8000) != 0;
		if (nudge_alt_down && !alt_now && nudge_target) {
			// Leave the menu mode that Alt switched the frame into, then take the focus back.
			if (wxWindow *top = wxGetTopLevelParent(this)) {
				::SendMessage((HWND)top->GetHWND(), WM_CANCELMODE, 0, 0);
				::SetForegroundWindow((HWND)top->GetHWND());
			}
			nudge_target->SetFocus();
		}
		nudge_alt_down = alt_now;
	}
#endif
	bool focused;
#ifdef __WINDOWS__
	focused = ::GetFocus() == static_cast<HWND>(nudge_target->GetHandle());
#else
	focused = nudge_target->HasFocus();
#endif

	// Alt puts the frame into menu mode and steals the focus, and WM_MOUSEWHEEL follows the
	// focus - so after Alt+wheel the wheel stopped reaching the field until it was clicked
	// again. If the pointer is still on the armed field, hand the focus back.
	if (!focused && nudge_target) {
		const wxRect r(nudge_target->ClientToScreen(wxPoint(0, 0)), nudge_target->GetSize());
		if (r.Contains(wxGetMousePosition())) {
			nudge_target->SetFocus();
			return;
		}
	}
	// Hide the readout as soon as the pointer is outside the field rectangle: the mouse-leave
	// event is unreliable here (a sibling control can swallow it), so poll the position instead.
	if (nudge_target) {
		const wxRect field_rect(nudge_target->ClientToScreen(wxPoint(0, 0)), nudge_target->GetSize());
		if (!field_rect.Contains(wxGetMousePosition())) {
			HideNudgeTipFade();
			return;
		}
	}
	// The poll never dismisses: whether the nudge ends is decided by the focus event,
	// which knows where the focus went. This only keeps the tip visible and anchored.
	if (!focused)
		return;

	// Aegisub re-applies the control tooltips on every field update, so a one-off UnsetToolTip
	// is not enough: keep clearing it while the nudge is active, otherwise the native hover
	// tooltip and our readout overlap.
#ifdef __WXMSW__
	// Correct the placement once, after the tooltip has really moved: the reference point
	// semantics make the first request land somewhere else.
	if (nudge_tt_need_fix && nudge_tt) {
		RECT rc = {};
		if (::GetWindowRect((HWND)nudge_tt, &rc)) {
			const int dx = nudge_tt_want_left - rc.left;
			const int dy = nudge_tt_want_bottom - rc.bottom;
			if (dx || dy) {
				nudge_tt_last_x += dx;
				nudge_tt_last_y += dy;
				if (nudge_tt_added) {
					TOOLINFO fi = {};
					fi.cbSize = sizeof(fi);
					fi.uFlags = TTF_TRACK | TTF_ABSOLUTE;
					fi.hwnd = (HWND)wxGetTopLevelParent(this)->GetHWND();
					fi.uId = 1;
					::SendMessage((HWND)nudge_tt, TTM_TRACKPOSITION, 0,
					               MAKELPARAM(nudge_tt_last_x, nudge_tt_last_y));
				}
			}
		}
		nudge_tt_need_fix = false;
	}
#endif

	// Self-healing: a shown window with alpha 0 is invisible, and looked exactly like a
	// vanished tip. Snap it to full opacity instead of depending on the fade timer.
	if (nudge_frame && nudge_frame->IsShown()) {
		auto *tip = static_cast<NudgeTipFrame *>(nudge_frame);
		if (nudge_fade_target != 0 && tip->Alpha() < 255) {
			nudge_fade = NUDGE_FADE_MAX;
			nudge_fade_target = NUDGE_FADE_MAX;
			tip->SetAlpha(255);
			return;
		}
	}

	if (!NudgeTipReallyVisible() || nudge_fade_target == 0)
		RefreshNudge();
}

void SubsEditBox::DismissNudge() {
#ifdef __WXMSW__
	g_nudge_armed = false;
#endif

#ifdef __WXMSW__
	// Holding Alt puts the frame into menu mode, which fires a spurious focus change. Ending the
	// nudge there made the user click the field again after every Alt+wheel adjustment.
	if (::GetKeyState(VK_MENU) & 0x8000)
		return;
#endif

	if (nudge_status_shown) {
		if (wxFrame *frame = wxDynamicCast(wxGetTopLevelParent(this), wxFrame))
			frame->SetStatusText(wxString(), 0);
		nudge_status_shown = false;
	}
	nudge_track_timer.Stop();
	if (nudge_committing || nudge_dismissing)
		return;

	HideNudgeTipFade();
	nudge_target = nullptr;

	// The focus is deliberately left alone: forcing it elsewhere stole the next click and
	// made row changes need two clicks. The tip is only hidden when the field really loses
	// the focus, so "tip visible" and "field being edited" always stay in sync.
}

void SubsEditBox::HideNudgeTipFade() {
	NudgeLog("nudge hide");
#ifdef __WXMSW__
	if (nudge_tt) {
		// Fade the layered window out first: the native tooltip does the same.
		nudge_fade = 255;
		nudge_fade_target = 0;
		nudge_fade_timer.Start(16);
		return;
	}
#endif
	if (nudge_status_shown) {
		if (wxFrame *frame = wxDynamicCast(wxGetTopLevelParent(this), wxFrame))
			frame->SetStatusText(wxString(), 0);
		nudge_status_shown = false;
	}
}

void SubsEditBox::ApplyNudgeFade() {
#ifdef __WXMSW__
	if (!nudge_tt) {
		nudge_fade_timer.Stop();
		return;
	}
	if (nudge_fade > 0) {
		nudge_fade = std::max(0, nudge_fade - 51);
		::SetLayeredWindowAttributes((HWND)nudge_tt, 0, (BYTE)nudge_fade, LWA_ALPHA);
		if (nudge_fade > 0)
			return;
	}
	nudge_fade_timer.Stop();
	TOOLINFO ti = {};
	ti.cbSize = sizeof(ti);
	ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
	ti.hwnd = (HWND)wxGetTopLevelParent(this)->GetHWND();
	ti.uId = 1;
	::SendMessage((HWND)nudge_tt, TTM_TRACKACTIVATE, FALSE, (LPARAM)&ti);
	// Restore full opacity for the next time it is shown.
	::SetLayeredWindowAttributes((HWND)nudge_tt, 0, 255, LWA_ALPHA);
	nudge_fade = 255;
#endif
}
















void SubsEditBox::ShowNudgeTip(wxString const &text) {
	if (!NudgeTargetValid(nudge_target)) {
		nudge_target = nullptr;
		return;
	}

	// Status bar readout (always visible, never interferes with anything).
	if (wxFrame *frame = wxDynamicCast(wxGetTopLevelParent(this), wxFrame)) {
		if (frame->GetStatusBar() && frame->GetStatusBar()->GetStatusText(0) != text)
			frame->SetStatusText(text, 0);
		nudge_status_shown = true;
	}

	// The floating readout stays disabled: as a top-most system window it kept landing on the
	// desktop or over other applications. The status bar above is the readout.
	return;

	// While the nudge runs the field's own tooltip stays silenced (see StartNudge), so our
	// readout is the only hint on screen.
#ifdef __WXMSW__
	wxFrame *frame = wxDynamicCast(wxGetTopLevelParent(this), wxFrame);
	if (!frame)
		return;

	if (!nudge_tt) {
		nudge_tt = ::CreateWindowEx(WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
		                            TOOLTIPS_CLASS, nullptr,
		                            WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
		                            CW_USEDEFAULT, CW_USEDEFAULT,
		                            CW_USEDEFAULT, CW_USEDEFAULT,
		                            (HWND)frame->GetHWND(), nullptr, nullptr, nullptr);
		if (!nudge_tt)
			return;
	}

	const std::wstring wtext = text.ToStdWstring();
	TOOLINFO ti = {};
	ti.cbSize = sizeof(ti);
	ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
	ti.hwnd = (HWND)frame->GetHWND();
	ti.uId = 1;
	ti.lpszText = const_cast<wchar_t *>(wtext.c_str());
	::SendMessage((HWND)nudge_tt, TTM_ADDTOOL, 0, (LPARAM)&ti);
	::SendMessage((HWND)nudge_tt, TTM_UPDATETIPTEXT, 0, (LPARAM)&ti);

	// Position before activating so nothing flashes in a corner, then snap exactly.
	const wxPoint origin = nudge_target->ClientToScreen(wxPoint(0, 0));
	const wxSize size = nudge_target->GetSize();
	int x = origin.x;
	int y = origin.y - 34;
	if (y < 10)
		y = origin.y + size.GetHeight() + 22;
	::SendMessage((HWND)nudge_tt, TTM_TRACKPOSITION, 0, MAKELPARAM(x, y));
	::SendMessage((HWND)nudge_tt, TTM_TRACKACTIVATE, TRUE, (LPARAM)&ti);
	PlaceNudgeTooltip();
#endif
}

/// Put the readout exactly where we want it: left edge on the field's left edge, bottom edge
/// just above the field. SetWindowPos is used because TTM_TRACKPOSITION only takes a reference
/// point and lets the system decide the real placement.
void SubsEditBox::PlaceNudgeTooltip() {
#ifdef __WXMSW__
	// The panel can be torn down while a tick is pending: never dereference a stale target.
	if (!NudgeTargetValid(nudge_target)) {
		nudge_target = nullptr;
		return;
	}
	if (!nudge_tt || !nudge_target || !nudge_target->GetHandle())
		return;

	RECT rc = {};
	if (!::GetWindowRect((HWND)nudge_tt, &rc))
		return;
	const int tip_w = rc.right - rc.left;
	const int tip_h = rc.bottom - rc.top;
	if (tip_w <= 0 || tip_h <= 0)
		return;

	const wxPoint origin = nudge_target->ClientToScreen(wxPoint(0, 0));
	const wxSize size = nudge_target->GetSize();
	const int display_index = wxDisplay::GetFromWindow(nudge_target);
	const wxRect area = (display_index >= 0 ? wxDisplay(display_index) : wxDisplay()).GetClientArea();

	int x = origin.x;
	int y = origin.y - tip_h - 6;
	if (y < area.GetTop() + 2)
		y = origin.y + size.GetHeight() + 6;
	if (x + tip_w > area.GetRight())
		x = area.GetRight() - tip_w;
	if (x < area.GetLeft())
		x = area.GetLeft();

	::SetWindowPos((HWND)nudge_tt, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
	NudgeLog("nudge tooltip placed at %d,%d (%dx%d)", x, y, tip_w, tip_h);
#endif
}

/// Apply one wheel notch (or 10 with Alt) to the given field.
void SubsEditBox::NudgeApplyWheel(wxWindow *field, bool up, bool alt) {
	int steps = up ? -1 : 1;
	if (alt)
		steps *= 10;


	nudge_committing = true;
	const int before = NudgeFieldValue(field);
	NudgeSetValue(field, before + steps);
	NudgeLog("nudge wheel from=%d by=%d", before, steps);
	nudge_committing = false;
	RefreshNudge();
}

void SubsEditBox::SetupNudgeField(wxWindow *field) {

	// Clicking the field re-arms the tip even when it is already the focused control
	// (e.g. after clicking the title bar the focus never moved, so no focus event fired).
	field->Bind(wxEVT_LEFT_DOWN, [this, field](wxMouseEvent &evt) {
		evt.Skip();
		CallAfter([this, field] {
			if (!WheelAdjustEnabled())
				return;

			// Time fields have nothing to nudge while time mode is active: no tip at all.
			if (auto *te = dynamic_cast<TimeEdit *>(field)) {
				if (!te->IsByFrame()) {
					StopNudge();
					return;
				}
			}

			// Re-arm through StartNudge so everything it does also happens here: the base
			// snapshot, the tip setup AND the suspension of the control's own hover tooltip.
			// Duplicating the body skipped that suspension, which made both tips show at once.
			StartNudge(field);
			RefreshNudge();
		});
	});
	field->Bind(wxEVT_SET_FOCUS, [this, field](wxFocusEvent &evt) {
		evt.Skip();
		NudgeLog("nudge diag set_focus");
		StartNudge(field);
	});

#ifdef __WXMSW__
	if (wxWindow *top = wxGetTopLevelParent(this)) {
		HWND top_hwnd = (HWND)top->GetHWND();
		if (top_hwnd && !g_nudge_prev_proc) {
			g_nudge_prev_proc = (WNDPROC)::SetWindowLongPtr(top_hwnd, GWLP_WNDPROC,
			                                              (LONG_PTR)NudgeTopLevelProc);
		}
	}
#endif
	// WM_MOUSEWHEEL follows the focused window. Alt hands the focus to the menu bar, so the
	// wheel stopped reaching the field after an Alt+wheel. This frame-level handler routes
	// the wheel back to the armed field whenever the pointer is over it.
	if (wxWindow *top = wxGetTopLevelParent(this)) {
		top->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent &evt) {
			if (!nudge_target || !WheelAdjustEnabled()) {
				evt.Skip();
				return;
			}
			const wxRect r(nudge_target->ClientToScreen(wxPoint(0, 0)), nudge_target->GetSize());
			if (!r.Contains(wxGetMousePosition())) {
				evt.Skip();
				return;
			}
			if (auto *te = dynamic_cast<TimeEdit *>(nudge_target)) {
				if (!te->IsByFrame()) {
					evt.Skip();
					return;
				}
			}
			NudgeApplyWheel(nudge_target, evt.GetWheelRotation() > 0, evt.ControlDown());
		});
	}
	// The floating tip is a top-level window and can briefly take focus; clearing the
	// nudge target here would turn subsequent wheel notches into no-ops.
	field->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent &evt) {
		evt.Skip();
		// GetWindow() is the window that receives the focus. Only a focus transfer to a
		// *sibling control* ends the nudge:
		//   nullptr / top-level window -> border click, app activation, or the tip window
		//                                 itself; the field keeps the caret in all of those
		wxWindow *next = evt.GetWindow();
		NudgeLog("nudge diag kill_focus next=%p toplevel=%d", (void *)next,
		         next ? (int)next->IsTopLevel() : -1);
		if (!next || next->IsTopLevel())
			return;
		DismissNudge();
	});

	// Only hide the tip: clearing the target here would break the wheel, because
	// showing the tip itself can generate a LEAVE_WINDOW for the field.


	// Typing into the field updates the delta too, e.g. 1234 -> 12340 shows +11106.
	field->Bind(wxEVT_TEXT, [this, field](wxCommandEvent &evt) {
		evt.Skip();
		if (nudge_target == field)
			RefreshNudge();
	});

	// The system tooltip lingers in the wrong place in this build, so our own readout is
	// hidden explicitly as soon as the pointer leaves the field.
	field->Bind(wxEVT_LEAVE_WINDOW, [this, field](wxMouseEvent &evt) {
		evt.Skip();
		if (nudge_target == field)
			HideNudgeTipFade();
	});
	field->Bind(wxEVT_MOUSEWHEEL, [this, field](wxMouseEvent &evt) {

		// The wheel only works while the adjustment tip is actually on screen: hiding the
		// tip (title bar click, window move, line switch) always disarms the field.
		if (!WheelAdjustEnabled() || nudge_target != field) {
			NudgeLog("nudge diag wheel_reject enabled=%d match=%d shown=%d",
				(int)WheelAdjustEnabled(), (int)(nudge_target == field),
				(int)(nudge_frame && nudge_frame->IsShown()));
			evt.Skip();
			return;
		}

		// Frame fields only: in time mode a one-frame-ish nudge is meaningless
		if (auto *te = dynamic_cast<TimeEdit *>(field)) {
			if (!te->IsByFrame()) {
				evt.Skip();
				return;
			}
		}


		NudgeApplyWheel(field, evt.GetWheelRotation() > 0, evt.ControlDown());
	});
}

SubsEditBox::SubsEditBox(wxWindow *parent, agi::Context *context)
: wxPanel(parent, -1, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL | wxFULL_REPAINT_ON_RESIZE | (IsDarkMode() ? wxBORDER_STATIC : wxRAISED_BORDER), "SubsEditBox")
, c(context)
, undo_timer(GetEventHandler())
{
	using std::bind;

	// Top controls
	top_sizer = new wxBoxSizer(wxHORIZONTAL);

	comment_box = new wxCheckBox(this,-1,_("&Comment"));
	comment_box->SetToolTip(_("Comment this line out. Commented lines don't show up on screen."));
#ifdef __WXGTK__
	// Only supported in wxgtk
	comment_box->SetCanFocus(false);
#endif
	top_sizer->Add(comment_box, wxSizerFlags().Expand().Border(wxRIGHT, 5));

	style_box = MakeComboBox("Default", wxCB_READONLY, &SubsEditBox::OnStyleChange, _("Style for this line"));

	style_edit_button = new wxButton(this, -1, _("Edit"), wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
	style_edit_button->Bind(wxEVT_BUTTON, [=, this](wxCommandEvent&) {
		if (active_style) {
			DialogStyleEditor(this, active_style, c, nullptr, "", {}, GetPreferredFontFaceListAsync()).ShowModal();
		}
	});
	top_sizer->Add(style_edit_button, wxSizerFlags().Expand().Border(wxRIGHT));

	actor_box = new wxComboBox(this, -1, "", wxDefaultPosition, wxDefaultSize, 0, nullptr, wxCB_DROPDOWN | wxTE_PROCESS_ENTER);
	actor_box->SetToolTip(_("Actor name for this speech. This is only for reference, and is mainly useless."));
	actor_box->SetHint(_("Actor"));
	Bind(wxEVT_TEXT, &SubsEditBox::OnActorChange, this, actor_box->GetId());
	Bind(wxEVT_COMBOBOX, &SubsEditBox::OnActorChange, this, actor_box->GetId());
	top_sizer->Add(actor_box, wxSizerFlags(2).Expand().Border(wxRIGHT));

	effect_box = new wxComboBox(this, -1, "", wxDefaultPosition, wxDefaultSize, 0, nullptr, wxCB_DROPDOWN | wxTE_PROCESS_ENTER);
	effect_box->SetToolTip(_("Effect for this line. This can be used to store extra information for karaoke scripts, or for the effects supported by the renderer."));
	effect_box->SetHint(_("Effect"));
	Bind(wxEVT_TEXT, &SubsEditBox::OnEffectChange, this, effect_box->GetId());
	Bind(wxEVT_COMBOBOX, &SubsEditBox::OnEffectChange, this, effect_box->GetId());
	top_sizer->Add(effect_box, wxSizerFlags(3).Expand());

	char_count = new wxTextCtrl(this, -1, "0", wxDefaultPosition, wxDefaultSize, wxTE_READONLY | wxTE_CENTER);
	char_count->SetInitialSize(char_count->GetSizeFromTextSize(GetTextExtent(wxS("000"))));
	char_count->SetToolTip(_("Number of characters in the longest line of this subtitle."));

	top_sizer->Add(char_count, wxSizerFlags().Expand());

	// Middle controls
	middle_left_sizer = new wxBoxSizer(wxHORIZONTAL);

	layer = new wxSpinCtrl(this,-1,"",wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS | wxTE_PROCESS_ENTER,0,0x7FFFFFFF,0);
#ifndef __WXGTK3__
	// GTK3 has a bug that we cannot shrink the size of a widget, so do nothing there. See:
	//  http://gtk.10911.n7.nabble.com/gtk-widget-set-size-request-stopped-working-with-GTK3-td26274.html
	//  https://github.com/wxWidgets/wxWidgets/issues/18568
	layer->SetInitialSize(layer->GetSizeFromTextSize(GetTextExtent(wxS("00"))));
#endif
	layer->SetToolTip(_("Layer number"));
	middle_left_sizer->Add(layer, wxSizerFlags().CenterVertical());
	middle_left_sizer->AddSpacer(5);

	start_time = MakeTimeCtrl(_("Start time"), TIME_START);
	end_time   = MakeTimeCtrl(_("End time"), TIME_END);
	middle_left_sizer->AddSpacer(5);
	duration   = MakeTimeCtrl(_("Line duration"), TIME_DURATION);
	middle_left_sizer->AddSpacer(5);

	margin[0] = MakeMarginCtrl(_("Left Margin (0 = default from style)"), 0, _("left margin change"));
	margin[1] = MakeMarginCtrl(_("Right Margin (0 = default from style)"), 1, _("right margin change"));
	margin[2] = MakeMarginCtrl(_("Vertical Margin (0 = default from style)"), 2, _("vertical margin change"));
	middle_left_sizer->AddSpacer(5);

	// Middle-bottom controls
	middle_right_sizer = new wxBoxSizer(wxHORIZONTAL);
	MakeButton("edit/style/bold");
	MakeButton("edit/style/italic");
	MakeButton("edit/style/underline");
	MakeButton("edit/style/strikeout");
	MakeButton("edit/font");
	middle_right_sizer->AddSpacer(5);
	MakeButton("edit/color/primary");
	MakeButton("edit/color/secondary");
	MakeButton("edit/color/outline");
	MakeButton("edit/color/shadow");
	middle_right_sizer->AddSpacer(5);
	MakeButton("grid/line/next/create");
	MakeButton("grid/line/prev");
	middle_right_sizer->AddSpacer(4);
	MakeButton("edit/text_ltr");
	MakeButton("edit/text_rtl");
	middle_right_sizer->AddSpacer(10);
	toolbar_spacer = middle_right_sizer->AddSpacer(0);   // 隐藏按钮时用它占位，避免“时间/帧”回拢

	by_time = MakeRadio(_("T&ime"), true, _("Time by h:mm:ss.cs"));
	by_frame = MakeRadio(_("F&rame"), false, _("Time by frame number"));
	by_frame->Enable(false);

	split_box = new wxCheckBox(this,-1,_("Show Original"));
	split_box->SetToolTip(_("Show the contents of the subtitle line when it was first selected above the edit box. This is sometimes useful when editing subtitles or translating subtitles into another language."));
	split_box->Bind(wxEVT_CHECKBOX, &SubsEditBox::OnSplit, this);
	middle_right_sizer->Add(split_box, wxSizerFlags().Expand());

	// Main sizer
	wxSizer *main_sizer = new wxBoxSizer(wxVERTICAL);
	main_sizer->Add(top_sizer, wxSizerFlags().Expand().Border(wxALL, 3));
	main_sizer->Add(middle_left_sizer, wxSizerFlags().Expand().Border(wxLEFT | wxRIGHT | wxBOTTOM, 3));
	main_sizer->Add(middle_right_sizer, wxSizerFlags().Expand().Border(wxLEFT | wxRIGHT | wxBOTTOM, 3));

	// Text editor
	edit_ctrl = new SubsTextEditCtrl(this, wxDefaultSize, (IsDarkMode() ? wxBORDER_SIMPLE : wxBORDER_SUNKEN), c);
	edit_ctrl->Bind(wxEVT_CHAR_HOOK, &SubsEditBox::OnKeyDown, this);

	secondary_editor = new wxTextCtrl(this, -1, "", wxDefaultPosition, wxDefaultSize, (IsDarkMode() ? wxBORDER_SIMPLE : wxBORDER_SUNKEN) | wxTE_MULTILINE | wxTE_READONLY);
	UpdateSecondaryEditorFont();
	// Here we use the height of secondary_editor as the initial size of edit_ctrl,
	// which is more reasonable than the default given by wxWidgets.
	// See: https://github.com/wxWidgets/wxWidgets/issues/18471#comment:1
	//      https://github.com/wangqr/Aegisub/issues/4
	edit_ctrl->SetInitialSize(secondary_editor->GetSize());

	main_sizer->Add(secondary_editor, wxSizerFlags(1).Expand().Border(wxLEFT | wxRIGHT | wxBOTTOM, 3));
	main_sizer->Add(edit_ctrl, wxSizerFlags(1).Expand().Border(wxLEFT | wxRIGHT | wxBOTTOM, 3));
	main_sizer->Hide(secondary_editor);

	bottom_sizer = new wxBoxSizer(wxHORIZONTAL);
	bottom_sizer->Add(MakeBottomButton("edit/revert"), wxSizerFlags().Border(wxRIGHT));
	bottom_sizer->Add(MakeBottomButton("edit/clear"), wxSizerFlags().Border(wxRIGHT));
	bottom_sizer->Add(MakeBottomButton("edit/clear/text"), wxSizerFlags().Border(wxRIGHT));
	bottom_sizer->Add(MakeBottomButton("edit/insert_original"));
	main_sizer->Add(bottom_sizer);
	main_sizer->Hide(bottom_sizer);

	// BS_OWNERDRAW 控件的首次 WM_DRAWITEM 可能在窗口显示前被吞掉，
	// 延迟刷新确保窗口可见后触发正确的 owner-drawn 重绘
	if (IsDarkMode()) {
		CallAfter([this] {
			comment_box->Refresh();
			by_time->Refresh();
			by_frame->Refresh();
			split_box->Refresh();
		});
	}

	SetSizerAndFit(main_sizer);

	edit_ctrl->Bind(wxEVT_STC_MODIFIED, &SubsEditBox::OnChange, this);
	edit_ctrl->SetModEventMask(wxSTC_MOD_INSERTTEXT | wxSTC_MOD_DELETETEXT | wxSTC_STARTACTION);

	Bind(wxEVT_TEXT, &SubsEditBox::OnLayerEnter, this, layer->GetId());
	Bind(wxEVT_SPINCTRL, &SubsEditBox::OnLayerEnter, this, layer->GetId());
	Bind(wxEVT_CHECKBOX, &SubsEditBox::OnCommentChange, this, comment_box->GetId());

	Bind(wxEVT_CHAR_HOOK, &SubsEditBox::OnKeyDown, this);
	Bind(wxEVT_SIZE, &SubsEditBox::OnSize, this);
	Bind(wxEVT_TIMER, [=, this](wxTimerEvent&) { commit_id = -1; });
	// 每 400ms 读一次 AegiKit.ini，由程序自己控制按钮显隐
	toolbar_timer.SetOwner(this);
	Bind(wxEVT_TIMER, &SubsEditBox::OnToolbarTimer, this, toolbar_timer.GetId());
	toolbar_timer.Start(120);
	CallAfter([this] { ApplyInitialTimeMode(); });   // 仅启动时按默认值设置一次

	wxSizeEvent evt;
	OnSize(evt);

	file_changed_slot = c->ass->AddCommitListener(&SubsEditBox::OnCommit, this);
	connections = agi::signal::make_vector({
		context->project->AddTimecodesListener(&SubsEditBox::UpdateFrameTiming, this),
		context->selectionController->AddActiveLineListener(&SubsEditBox::OnActiveLineChanged, this),
		context->selectionController->AddSelectionListener(&SubsEditBox::OnSelectedSetChanged, this),
		context->initialLineState->AddChangeListener(&SubsEditBox::OnLineInitialTextChanged, this),
	 });

	// 监听图标大小变更，实时刷新编辑框按钮
	icon_size_slot = OPT_SUB("App/Toolbar Icon Size", &SubsEditBox::OnIconSizeChange, this);

	// 监听字幕编辑框字体设置变更，同步更新原文编辑框字体
	connections.push_back(OPT_SUB("Subtitle/Edit Box/Font Face", &SubsEditBox::UpdateSecondaryEditorFont, this));
	connections.push_back(OPT_SUB("Subtitle/Edit Box/Font Size", &SubsEditBox::UpdateSecondaryEditorFont, this));

	context->textSelectionController->SetControl(edit_ctrl);
	edit_ctrl->SetFocus();

	bool show_original = OPT_GET("Subtitle/Show Original")->GetBool();
	if (show_original) {
		split_box->SetValue(true);
		DoOnSplit(true);
	}

	// Moving or resizing the window keeps the tip alive: it simply re-anchors above its
	// field, because the field keeps the focus. Only losing the focus dismisses it.
	// The readout is topmost (that is what gives it the system drop shadow), so hide it as
	// soon as Aegisub itself loses the activation: it must never cover another application.
	if (wxWindow *top = wxGetTopLevelParent(this)) {
		top->Bind(wxEVT_ACTIVATE, [this](wxActivateEvent &evt) {
			evt.Skip();
			if (!evt.GetActive())
				DismissNudge();
		});
	}
	if (wxWindow *top = wxGetTopLevelParent(this)) {
		top->Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
			evt.Skip();
			ReanchorNudge();
		});
		top->Bind(wxEVT_MOVE, [this](wxMoveEvent &evt) {
			evt.Skip();
			ReanchorNudge();
		});
	}

	// Wheel nudge: fields remember their value at focus time and show the delta
	for (wxWindow *field : {static_cast<wxWindow *>(layer),
	                        static_cast<wxWindow *>(margin[0]),
	                        static_cast<wxWindow *>(margin[1]),
	                        static_cast<wxWindow *>(margin[2]),
	                        static_cast<wxWindow *>(start_time),
	                        static_cast<wxWindow *>(end_time),
	                        static_cast<wxWindow *>(duration)})
		SetupNudgeField(field);

	// Dragging the sash splitter resizes the edit box without resizing the frame
	Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
		evt.Skip();
		ReanchorNudge();
	});
	// 打开字幕时，加载视频的默认计时方式设置为"帧"（只在启动时判断一次）
	bool frame = false;
	{
		wxFileName ini(wxStandardPaths::Get().GetExecutablePath());
		ini.SetFullName("AegiKit.ini");
		if (ini.FileExists()) {
			wxFileInputStream stream(ini.GetFullPath());
			if (stream.IsOk()) {
				wxTextInputStream text(stream);
				while (!stream.Eof()) {
					wxString line = text.ReadLine();
					line.Trim(true).Trim(false);
					if (line.StartsWith("time_mode="))
						frame = line.EndsWith("frame");
				}
			}
		}
	}

	if (frame) {
		// 只在启动时检测一次：没视频时“帧”是禁用的，此时放弃，不再重试
		if (!by_frame->IsEnabled()) { toolbar_time_done = true; return; }
		if (!by_frame->GetValue()) by_frame->SetValue(true);
		toolbar_time_done = true;
	}
	else {
		if (!by_time->GetValue()) by_time->SetValue(true);
		toolbar_time_done = true;
	}
}

void SubsEditBox::OnToolbarTimer(wxTimerEvent&) {
	ApplyToolbarVisibility();
}

// 从 AegiKit.ini 读两个开关，由 Aegisub 自己控制按钮显隐并重排，
// 避免外部 ShowWindow 与 wx 布局互相抢占（窗口缩放时会来回抽搐）。
void SubsEditBox::ApplyToolbarVisibility() {
	wxFileName ini(wxStandardPaths::Get().GetExecutablePath());
	ini.SetFullName("AegiKit.ini");

	// 文件没变就直接返回，省掉每 120ms 的一次解析
	wxDateTime mtime;
	bool hasMtime = ini.FileExists() && ini.GetTimes(nullptr, &mtime, nullptr);
	if (hasMtime && toolbar_ini_time.IsValid() && mtime == toolbar_ini_time && toolbar_applied)
		return;
	if (hasMtime) toolbar_ini_time = mtime;

	bool hide_dir = false;
	bool show_prev = true;
	std::string time_mode = toolbar_time_mode;
	if (ini.FileExists()) {
		wxFileInputStream stream(ini.GetFullPath());
		if (stream.IsOk()) {
			wxTextInputStream text(stream);
			while (!stream.Eof()) {
				wxString line = text.ReadLine();
				line.Trim(true).Trim(false);
				if (line.StartsWith("hide_direction=")) hide_dir = line.EndsWith("1");
				else if (line.StartsWith("time_mode=")) time_mode = line.EndsWith("frame") ? "frame" : "time";
				else if (line.StartsWith("prev_button=")) show_prev = line.EndsWith("1");
			}
		}
	}

	bool changed = (hide_dir != toolbar_hide_dir) || (show_prev != toolbar_show_prev) ||
		(time_mode != toolbar_time_mode) || !toolbar_applied;
	toolbar_time_mode = time_mode;
	toolbar_hide_dir = hide_dir;
	toolbar_show_prev = show_prev;
	if (!changed) return;

	// 只做显隐：隐藏的按钮用等宽占位补上，后面的“时间/帧”保持原位，不回拢
	int reserved = 0;
	for (auto& pair : toolbar_buttons) {
		wxBitmapButton *btn = pair.first;
		const std::string& name = pair.second;
		if (name == "edit/text_ltr" || name == "edit/text_rtl") {
			btn->Show(!hide_dir);
			if (hide_dir) reserved += btn->GetSize().GetWidth();
		}
		else if (name == "grid/line/prev") {
			btn->Show(show_prev);
			if (!show_prev) reserved += btn->GetSize().GetWidth();
		}
	}
	if (toolbar_spacer)
		toolbar_spacer->SetMinSize(wxSize(reserved, 0));


	Layout();
	toolbar_applied = true;
}

void SubsEditBox::MakeButton(const char *cmd_name) {
	cmd::Command *command = cmd::get(cmd_name);
	wxBitmapButton *btn = new wxBitmapButton(this, -1, command->Icon(OPT_GET("App/Toolbar Icon Size")->GetInt(), GetContentScaleFactor()));
	ToolTipManager::Bind(btn, command->StrHelp(), "Subtitle Edit Box", cmd_name);

	middle_right_sizer->Add(btn, wxSizerFlags().Expand());
	btn->Bind(wxEVT_BUTTON, std::bind(&SubsEditBox::CallCommand, this, cmd_name));

	// 记录按钮与命令的映射，供图标大小变更时刷新
	icon_buttons.push_back({btn, command});
	toolbar_buttons.push_back(std::make_pair(btn, std::string(cmd_name)));
}

wxButton *SubsEditBox::MakeBottomButton(const char *cmd_name) {
	cmd::Command *command = cmd::get(cmd_name);
	wxButton *btn = new wxButton(this, -1, command->StrDisplay(c));
	ToolTipManager::Bind(btn, command->StrHelp(), "Subtitle Edit Box", cmd_name);

	btn->Bind(wxEVT_BUTTON, std::bind(&SubsEditBox::CallCommand, this, cmd_name));
	return btn;
}

wxComboBox *SubsEditBox::MakeComboBox(wxString const& initial_text, int style, void (SubsEditBox::*handler)(wxCommandEvent&), wxString const& tooltip) {
	wxString styles[] = { "Default" };
	wxComboBox *ctrl = new wxComboBox(this, -1, initial_text, wxDefaultPosition, wxDefaultSize, 1, styles, style | wxTE_PROCESS_ENTER);
	ctrl->SetToolTip(tooltip);
	top_sizer->Add(ctrl, wxSizerFlags(2).Expand().Border(wxRIGHT));
	Bind(wxEVT_COMBOBOX, handler, this, ctrl->GetId());
	return ctrl;
}

wxRadioButton *SubsEditBox::MakeRadio(wxString const& text, bool start, wxString const& tooltip) {
	wxRadioButton *ctrl = new wxRadioButton(this, -1, text, wxDefaultPosition, wxDefaultSize, start ? wxRB_GROUP : 0);
	ctrl->SetValue(start);
	ctrl->SetToolTip(tooltip);
	Bind(wxEVT_RADIOBUTTON, &SubsEditBox::OnFrameTimeRadio, this, ctrl->GetId());
	middle_right_sizer->Add(ctrl, wxSizerFlags().Expand().Border(wxRIGHT));
	return ctrl;
}

void SubsEditBox::OnCommit(int type) {
	wxEventBlocker blocker(this);

	initial_times.clear();

	if (type == AssFile::COMMIT_NEW || type & AssFile::COMMIT_STYLES) {
		wxString style = style_box->GetValue();
		style_box->Clear();
		style_box->Append(to_wx(c->ass->GetStyles()));
		style_box->Select(style_box->FindString(style));
		active_style = line ? c->ass->GetStyle(line->Style) : nullptr;
	}

	if (type == AssFile::COMMIT_NEW) {
		PopulateList(effect_box, AssDialogue_Effect);
		PopulateList(actor_box, AssDialogue_Actor);
		return;
	}
	else if (type & AssFile::COMMIT_STYLES)
		style_box->Select(style_box->FindString(to_wx(line->Style)));

	if (!(type ^ AssFile::COMMIT_ORDER)) return;

	SetControlsState(!!line);
	UpdateFields(type, true);
}

void SubsEditBox::UpdateFields(int type, bool repopulate_lists) {
	if (!line) return;

	if (type & AssFile::COMMIT_DIAG_TIME) {
		start_time->SetTime(line->Start);
		end_time->SetTime(line->End);
		SetDurationField();
	}

	if (type & AssFile::COMMIT_DIAG_TEXT) {
		edit_ctrl->SetTextTo(line->Text);
		UpdateCharacterCount(line->Text);
	}

	if (type & AssFile::COMMIT_DIAG_META) {
		layer->SetValue(line->Layer);
		for (size_t i = 0; i < margin.size(); ++i)
			change_value(margin[i], std::to_wstring(line->Margin[i]));
		comment_box->SetValue(line->Comment);
		style_box->Select(style_box->FindString(to_wx(line->Style)));
		active_style = line ? c->ass->GetStyle(line->Style) : nullptr;
		style_edit_button->Enable(active_style != nullptr);

		if (repopulate_lists) PopulateList(effect_box, AssDialogue_Effect);
		effect_box->ChangeValue(to_wx(line->Effect));
		effect_box->SetStringSelection(to_wx(line->Effect));

		if (repopulate_lists) PopulateList(actor_box, AssDialogue_Actor);
		actor_box->ChangeValue(to_wx(line->Actor));
		actor_box->SetStringSelection(to_wx(line->Actor));
	}

	// Baselines are per line: they survive switching between fields of the same line
	// (so an edited start/end/duration keeps reporting its accumulated change) and are
	// dropped when a different line becomes active.
	AssDialogue *nudge_line_now = c->selectionController->GetActiveLine();
	if (nudge_line_now != nudge_line) {
		nudge_line = nudge_line_now;
		nudge_bases.clear();
	}
	if (nudge_target && nudge_target->HasFocus()) {
		nudge_base = NudgeBaseFor(nudge_target);
		if (nudge_frame && nudge_frame->IsShown())
			RefreshNudge();
	}
}

void SubsEditBox::PopulateList(wxComboBox *combo, boost::flyweight<std::string> AssDialogue::*field) {
	wxEventBlocker blocker(this);

	std::unordered_set<boost::flyweight<std::string>> values;
	for (auto const& line : c->ass->Events) {
		auto const& value = line.*field;
		if (!value.get().empty())
			values.insert(value);
	}

	wxArrayString arrstr;
	arrstr.reserve(values.size());
	transform(values.begin(), values.end(), std::back_inserter(arrstr),
		(wxString (*)(std::string const&))to_wx);

	arrstr.Sort();

	combo->Freeze();
	long pos = combo->GetInsertionPoint();
	wxString value = combo->GetValue();

	combo->Set(arrstr);
	combo->ChangeValue(value);
	combo->SetStringSelection(value);
	combo->SetInsertionPoint(pos);
	combo->Thaw();
}

void SubsEditBox::OnActiveLineChanged(AssDialogue *new_line) {
	wxEventBlocker blocker(this);
	line = new_line;
	commit_id = -1;

	UpdateFields(AssFile::COMMIT_DIAG_FULL, false);
}

void SubsEditBox::OnSelectedSetChanged() {
	initial_times.clear();
}

void SubsEditBox::OnLineInitialTextChanged(std::string const& new_text) {
	if (split_box->IsChecked())
		secondary_editor->SetValue(to_wx(new_text));
}

void SubsEditBox::UpdateFrameTiming(agi::vfr::Framerate const& fps) {
	if (fps.IsLoaded()) {
		by_frame->Enable(true);
	}
	else {
		by_frame->Enable(false);
		by_time->SetValue(true);
	}
	// BS_OWNERDRAW 按钮调用 EnableWindow 后系统不自动失效重绘，需显式刷新
	by_frame->Refresh();

	if (!fps.IsLoaded()) {
		start_time->SetByFrame(false);
		end_time->SetByFrame(false);
		duration->SetByFrame(false);
		c->subsGrid->SetByFrame(false);
	}
}

void SubsEditBox::OnKeyDown(wxKeyEvent &event) {
	if (!osx::ime::process_key_event(edit_ctrl, event))
		hotkey::check("Subtitle Edit Box", c, event);
}

void SubsEditBox::OnChange(wxStyledTextEvent &event) {
	if (line && edit_ctrl->GetTextRaw().data() != line->Text.get()) {
		if (event.GetModificationType() & wxSTC_STARTACTION)
			commit_id = -1;
		CommitText(_("modify text"));
		UpdateCharacterCount(line->Text);
	}
}

void SubsEditBox::Commit(wxString const& desc, int type, bool amend, AssDialogue *line) {
	file_changed_slot.Block();
	commit_id = c->ass->Commit(desc, type, (amend && desc == last_commit_type) ? commit_id : -1, line);
	file_changed_slot.Unblock();
	last_commit_type = desc;
	last_time_commit_type = -1;
	initial_times.clear();
	undo_timer.Start(30000, wxTIMER_ONE_SHOT);
}

template<class setter>
void SubsEditBox::SetSelectedRows(setter set, wxString const& desc, int type, bool amend) {
	auto const& sel = c->selectionController->GetSelectedSet();
	for_each(sel.begin(), sel.end(), set);
	Commit(desc, type, amend, sel.size() == 1 ? *sel.begin() : nullptr);
}

template<class T>
void SubsEditBox::SetSelectedRows(T AssDialogueBase::*field, T value, wxString const& desc, int type, bool amend) {
	SetSelectedRows([&](AssDialogue *d) { d->*field = value; }, desc, type, amend);
}

template<class T>
void SubsEditBox::SetSelectedRows(T AssDialogueBase::*field, wxString const& value, wxString const& desc, int type, bool amend) {
	boost::flyweight<std::string> conv_value(from_wx(value));
	SetSelectedRows([&](AssDialogue *d) { d->*field = conv_value; }, desc, type, amend);
}

void SubsEditBox::CommitText(wxString const& desc) {
	auto data = edit_ctrl->GetTextRaw();
	SetSelectedRows(&AssDialogue::Text, boost::flyweight<std::string>(data.data(), data.length()), desc, AssFile::COMMIT_DIAG_TEXT, true);
}

void SubsEditBox::CommitTimes(TimeField field) {
	auto const& sel = c->selectionController->GetSelectedSet();
	for (AssDialogue *d : sel) {
		if (!initial_times.count(d))
			initial_times[d] = {d->Start, d->End};

		switch (field) {
			case TIME_START:
				initial_times[d].first = d->Start = start_time->GetTime();
				d->End = std::max(d->Start, initial_times[d].second);
				break;

			case TIME_END:
				initial_times[d].second = d->End = end_time->GetTime();
				d->Start = std::min(d->End, initial_times[d].first);
				break;

			case TIME_DURATION:
				if (by_frame->GetValue()) {
					auto const& fps = c->project->Timecodes();
					d->End = fps.TimeAtFrame(fps.FrameAtTime(d->Start, agi::vfr::START) + duration->GetFrame() - 1, agi::vfr::END);
				}
				else
					d->End = d->Start + duration->GetTime();
				initial_times[d].second = d->End;
				break;
		}
	}

	start_time->SetTime(line->Start);
	end_time->SetTime(line->End);

	if (field != TIME_DURATION)
		SetDurationField();

	if (field != last_time_commit_type)
		commit_id = -1;

	last_time_commit_type = field;
	file_changed_slot.Block();
	commit_id = c->ass->Commit(_("modify times"), AssFile::COMMIT_DIAG_TIME, commit_id, sel.size() == 1 ? *sel.begin() : nullptr);
	file_changed_slot.Unblock();
}

void SubsEditBox::SetDurationField() {
	// With VFR, the frame count calculated from the duration in time can be
	// completely wrong (since the duration is calculated as if it were a start
	// time), so we need to explicitly set it with the correct units.
	if (by_frame->GetValue())
		duration->SetFrame(end_time->GetFrame() - start_time->GetFrame() + 1);
	else
		duration->SetTime(end_time->GetTime() - start_time->GetTime());
}

void SubsEditBox::OnSize(wxSizeEvent &evt) {
	int availableWidth = GetVirtualSize().GetWidth();
	int midMin = middle_left_sizer->GetMinSize().GetWidth();
	int botMin = middle_right_sizer->GetMinSize().GetWidth();
	bool changed = false;

	if (button_bar_split) {
		if (availableWidth > midMin + botMin) {
			Freeze();
			GetSizer()->Detach(middle_right_sizer);
			middle_left_sizer->Add(middle_right_sizer, 0, wxALIGN_CENTER_VERTICAL);
			button_bar_split = false;
			changed = true;
			Thaw();
		}
	}
	else {
		if (availableWidth < midMin) {
			Freeze();
			middle_left_sizer->Detach(middle_right_sizer);
			GetSizer()->Insert(2, middle_right_sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 3);
			button_bar_split = true;
			changed = true;
			Thaw();
		}
	}

	if (changed) {
		GetSizer()->Layout();
		// Thaw 后窗口已解冻，直接刷新面板背景
		Refresh(true);
	}
	evt.Skip();
}

void SubsEditBox::OnFrameTimeRadio(wxCommandEvent &event) {
	event.Skip();

	bool byFrame = by_frame->GetValue();
	start_time->SetByFrame(byFrame);
	end_time->SetByFrame(byFrame);
	duration->SetByFrame(byFrame);
	c->subsGrid->SetByFrame(byFrame);

	SetDurationField();
}

void SubsEditBox::SetControlsState(bool state) {
	if (state == controls_enabled) return;
	controls_enabled = state;

	Enable(state);
	if (!state) {
		wxEventBlocker blocker(this);
		edit_ctrl->SetTextTo("");
	}

	// 直接刷新 owner-drawn 控件，确保文字颜色与启用状态一致
	comment_box->Refresh();
	by_time->Refresh();
	by_frame->Refresh();
	split_box->Refresh();
}

void SubsEditBox::OnSplit(wxCommandEvent&) {
	bool show_original = split_box->IsChecked();
	DoOnSplit(show_original);
	OPT_SET("Subtitle/Show Original")->SetBool(show_original);
}

void SubsEditBox::DoOnSplit(bool show_original) {
	Freeze();
	if (show_original)
		secondary_editor->SetValue(to_wx(c->initialLineState->GetInitialText()));

	GetSizer()->Show(secondary_editor, show_original);
	GetSizer()->Show(bottom_sizer, show_original);
	RefreshFittingSize(this);
	Thaw();
	SendSizeEventToParent();
}

void SubsEditBox::UpdateSecondaryEditorFont() {
	wxFont font = *wxNORMAL_FONT;
	font.SetEncoding(wxFONTENCODING_DEFAULT);
	wxString fontname = FontFace("Subtitle/Edit Box");
	if (!fontname.empty()) font.SetFaceName(fontname);
	font.SetPointSize(OPT_GET("Subtitle/Edit Box/Font Size")->GetInt());
	secondary_editor->SetFont(font);
}

void SubsEditBox::OnStyleChange(wxCommandEvent &evt) {
	SetSelectedRows(&AssDialogue::Style, new_value(style_box, evt), _("style change"), AssFile::COMMIT_DIAG_META);
	active_style = c->ass->GetStyle(line->Style);
}

void SubsEditBox::OnActorChange(wxCommandEvent &evt) {
	bool amend = evt.GetEventType() == wxEVT_TEXT;
	SetSelectedRows(AssDialogue_Actor, new_value(actor_box, evt), _("actor change"), AssFile::COMMIT_DIAG_META, amend);
	PopulateList(actor_box, AssDialogue_Actor);
}

void SubsEditBox::OnLayerEnter(wxCommandEvent &evt) {
	SetSelectedRows(&AssDialogue::Layer, evt.GetInt(), _("layer change"),
		AssFile::COMMIT_DIAG_META, nudge_committing);
}

void SubsEditBox::OnEffectChange(wxCommandEvent &evt) {
	bool amend = evt.GetEventType() == wxEVT_TEXT;
	SetSelectedRows(AssDialogue_Effect, new_value(effect_box, evt), _("effect change"), AssFile::COMMIT_DIAG_META, amend);
	PopulateList(effect_box, AssDialogue_Effect);
}

void SubsEditBox::OnCommentChange(wxCommandEvent &evt) {
	SetSelectedRows(&AssDialogue::Comment, !!evt.GetInt(), _("comment change"), AssFile::COMMIT_DIAG_META);
}

void SubsEditBox::CallCommand(const char *cmd_name) {
	cmd::call(cmd_name, c);
	edit_ctrl->SetFocus();
}

void SubsEditBox::UpdateCharacterCount(std::string const& text) {
	int ignore = agi::IGNORE_BLOCKS;
	if (OPT_GET("Subtitle/Character Counter/Ignore Whitespace")->GetBool())
		ignore |= agi::IGNORE_WHITESPACE;
	if (OPT_GET("Subtitle/Character Counter/Ignore Punctuation")->GetBool())
		ignore |= agi::IGNORE_PUNCTUATION;
	size_t length = agi::MaxLineLength(text, ignore);
	char_count->SetValue(std::to_wstring(length));
	size_t limit = (size_t)OPT_GET("Subtitle/Character Limit")->GetInt();
	if (limit && length > limit) {
		auto err_opt = GetThemeOptValue("Colour/Subtitle/Syntax/Background/Error");
		if (err_opt->GetType() == agi::OptionType::Color)
			char_count->SetBackgroundColour(to_wx(err_opt->GetColor()));
		else
			char_count->SetBackgroundColour(GetSemanticErrorColour());
	}
	else
		char_count->SetBackgroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOW));
}

wxTextCtrl *SubsEditBox::MakeMarginCtrl(wxString const& tooltip, int margin, wxString const& commit_msg) {
	wxTextCtrl *ctrl = new wxTextCtrl(this, -1, "", wxDefaultPosition, wxDefaultSize, wxTE_CENTRE | wxTE_PROCESS_ENTER, IntValidator(0, true));
	ctrl->SetInitialSize(ctrl->GetSizeFromTextSize(GetTextExtent(wxS("0000"))));
	ctrl->SetMaxLength(5);
	ctrl->SetToolTip(tooltip);
	middle_left_sizer->Add(ctrl, wxSizerFlags().CenterVertical());

	Bind(wxEVT_TEXT, [=, this](wxCommandEvent&) {
		int value = std::clamp(atoi(ctrl->GetValue().utf8_str()), -9999, 99999);
		SetSelectedRows([&](AssDialogue *d) { d->Margin[margin] = value; },
			commit_msg, AssFile::COMMIT_DIAG_META, nudge_committing);
	}, ctrl->GetId());

	return ctrl;
}
TimeEdit *SubsEditBox::MakeTimeCtrl(wxString const& tooltip, TimeField field) {
	TimeEdit *ctrl = new TimeEdit(this, -1, c, "", wxDefaultSize, field == TIME_END);
	ctrl->SetInitialSize(ctrl->GetSizeFromTextSize(GetTextExtent(wxS("0:00:00.000"))));
	ctrl->SetToolTip(tooltip);
	Bind(wxEVT_TEXT, [=, this](wxCommandEvent&) { CommitTimes(field); }, ctrl->GetId());
	ctrl->Bind(wxEVT_CHAR_HOOK, time_edit_char_hook);
	middle_left_sizer->Add(ctrl, wxSizerFlags().CenterVertical());
	return ctrl;
}
void SubsEditBox::OnIconSizeChange(agi::OptionValue const& opt) {
	int icon_size = opt.GetInt();
	double scale = GetContentScaleFactor();
	for (auto& [btn, command] : icon_buttons) {
		btn->SetBitmapLabel(command->Icon(icon_size, scale));
	}
	middle_right_sizer->Layout();
}
// 打开字幕时，按 AegiKit.ini 的 time_mode 设置默认计时方式（只做一次）
void SubsEditBox::ApplyInitialTimeMode() {
	if (toolbar_time_done)
		return;

	bool frame = false;
	wxFileName ini(wxStandardPaths::Get().GetExecutablePath());
	ini.SetFullName("AegiKit.ini");
	if (ini.FileExists()) {
		wxFileInputStream stream(ini.GetFullPath());
		if (stream.IsOk()) {
			wxTextInputStream text(stream);
			while (!stream.Eof()) {
				wxString line = text.ReadLine();
				line.Trim(true).Trim(false);
				if (line.StartsWith("time_mode="))
					frame = line.EndsWith("frame");
			}
		}
	}

	if (frame) {
		// 没视频时“帧”是禁用的，此时放弃，不再重试
		if (!by_frame->IsEnabled()) { toolbar_time_done = true; return; }
		if (!by_frame->GetValue()) by_frame->SetValue(true);
		toolbar_time_done = true;
	}
	else {
		if (!by_time->GetValue()) by_time->SetValue(true);
		toolbar_time_done = true;
	}
}


SubsEditBox::~SubsEditBox() {
	// Stop every nudge timer first: a pending tick during teardown would touch dead members.
	nudge_track_timer.Stop();
	nudge_fade_timer.Stop();
	nudge_target = nullptr;

#ifdef __WXMSW__
	if (nudge_tt) {
		::DestroyWindow((HWND)nudge_tt);
		nudge_tt = nullptr;
		nudge_tt_added = false;
	}
#endif
	if (nudge_frame) {
		nudge_frame->Destroy();
		nudge_frame = nullptr;
		nudge_tip = nullptr;
	}
}
