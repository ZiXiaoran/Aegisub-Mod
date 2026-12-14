// Copyright (c) 2005, Rodrigo Braz Monteiro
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

#include <array>
#include <boost/container/map.hpp>
#include <boost/flyweight/flyweight_fwd.hpp>
#include <vector>

#include <wx/combobox.h>
#include <wx/panel.h>
#include <wx/timer.h>
#include <wx/datetime.h>

#include <libaegisub/signal.h>

#include <map>

namespace agi::vfr { class Framerate; }
namespace agi { struct Context; }
namespace agi { class Time; }
namespace agi { class OptionValue; }
namespace cmd { class Command; }
class AssDialogue;
class AssStyle;
class SubsTextEditCtrl;
class TimeEdit;
class wxButton;
class wxCheckBox;
class wxRadioButton;
class wxSizer;
class wxSpinCtrl;
class wxStyledTextCtrl;
class wxStyledTextEvent;
class wxTextCtrl;
struct AssDialogueBase;

/// @brief Main subtitle edit box
///
/// Controls the text edit and all surrounding controls
class SubsEditBox final : public wxPanel {
	enum TimeField {
		TIME_START = 0,
		TIME_END,
		TIME_DURATION
	};

	std::vector<agi::signal::Connection> connections;

	/// Currently active dialogue line
	AssDialogue *line = nullptr;
	AssStyle *active_style = nullptr;

	/// Are the buttons currently split into two lines?
	bool button_bar_split = true;
	/// Are the controls currently enabled?
	bool controls_enabled = true;

	agi::Context *c;

	agi::signal::Connection file_changed_slot;

	// Box controls
	wxCheckBox *comment_box;
	wxComboBox *style_box;
	wxButton *style_edit_button;
	wxComboBox *actor_box;
	TimeEdit *start_time;
	TimeEdit *end_time;
	TimeEdit *duration;
	wxSpinCtrl *layer;
	std::array<wxTextCtrl *, 3> margin;
	wxComboBox *effect_box;
	wxRadioButton *by_time;
	wxRadioButton *by_frame;
	wxTextCtrl *char_count;
	wxCheckBox *split_box;

	wxSizer *top_sizer;
	wxSizer *middle_left_sizer;
	wxSizer *middle_right_sizer;
	wxSizer *bottom_sizer;

	/// 图标按钮列表，用于响应图标大小变更
	std::vector<std::pair<wxBitmapButton*, cmd::Command*>> icon_buttons;
	/// 工具栏按钮（带命令名），用于按 AegiKit.ini 控制显隐
	std::vector<std::pair<wxBitmapButton*, std::string>> toolbar_buttons;
	wxTimer toolbar_timer;
	wxSizerItem *toolbar_spacer = nullptr;
	wxDateTime toolbar_ini_time;
	std::string toolbar_time_mode = "time";
	bool toolbar_time_done = false;
	bool toolbar_applied = false;
	bool toolbar_hide_dir = false;
	bool toolbar_show_prev = true;

public:
	void ApplyToolbarVisibility();
	void ApplyInitialTimeMode();
private:
	void OnToolbarTimer(wxTimerEvent&);

	/// 图标大小变更信号连接
	agi::signal::Connection icon_size_slot;

	/// 图标大小变更时刷新按钮
	void OnIconSizeChange(agi::OptionValue const& opt);

	void SetControlsState(bool state);
	/// @brief Update times of selected lines
	/// @param field Field which changed
	void CommitTimes(TimeField field);
	/// @brief Commits the current edit box contents
	/// @param desc Undo description to use
	void CommitText(wxString const& desc);
	void Commit(wxString const& desc, int type, bool amend, AssDialogue *line);

	/// Last commit ID for undo coalescing
	int commit_id = -1;

	/// Last used commit message to avoid coalescing different types of changes
	wxString last_commit_type;

	/// Last field to get a time commit, as they all have the same commit message
	int last_time_commit_type;

	/// Timer to stop coalescing changes after a break with no edits
	wxTimer undo_timer;

	/// The start and end times of the selected lines without changes made to
	/// avoid negative durations, so that they can be restored if future changes
	/// eliminate the negative durations
	boost::container::map<AssDialogue *, std::pair<agi::Time, agi::Time>> initial_times;

	// Constructor helpers
	wxTextCtrl *MakeMarginCtrl(wxString const& tooltip, int margin, wxString const& commit_msg);
	TimeEdit *MakeTimeCtrl(wxString const& tooltip, TimeField field);
	void MakeButton(const char *cmd_name);
	wxButton *MakeBottomButton(const char *cmd_name);
	wxComboBox *MakeComboBox(wxString const& initial_text, int style, void (SubsEditBox::*handler)(wxCommandEvent&), wxString const& tooltip);
	wxRadioButton *MakeRadio(wxString const& text, bool start, wxString const& tooltip);

	void OnChange(wxStyledTextEvent &event);
	void OnKeyDown(wxKeyEvent &event);

	void OnActiveLineChanged(AssDialogue *new_line);
	void OnSelectedSetChanged();
	void OnLineInitialTextChanged(std::string const& new_text);

	void OnFrameTimeRadio(wxCommandEvent &event);
	void OnStyleChange(wxCommandEvent &event);
	void OnActorChange(wxCommandEvent &event);
	void OnLayerEnter(wxCommandEvent &event);
	void OnCommentChange(wxCommandEvent &);
	void OnEffectChange(wxCommandEvent &);
	void OnSize(wxSizeEvent &event);
	void OnSplit(wxCommandEvent&);
	void DoOnSplit(bool show_original);

	/// 更新原文编辑框的字体设置，使其与用户自定义的字幕编辑框字体一致
	void UpdateSecondaryEditorFont();

	/// @brief Set a field in each selected line to a specified value
	/// @param set   Callable which updates a passed line
	/// @param desc  Undo description to use
	/// @param type  Commit type to use
	/// @param amend Coalesce sequences of commits of the same type
	template<class setter>
	void SetSelectedRows(setter set, wxString const& desc, int type, bool amend = false);

	/// @brief Set a field in each selected line to a specified value
	/// @param field Field to set
	/// @param value Value to set the field to
	/// @param desc  Undo description to use
	/// @param type  Commit type to use
	/// @param amend Coalesce sequences of commits of the same type
	template<class T>
	void SetSelectedRows(T AssDialogueBase::*field, T value, wxString const& desc, int type, bool amend = false);

	template<class T>
	void SetSelectedRows(T AssDialogueBase::*field, wxString const& value, wxString const& desc, int type, bool amend = false);

	/// @brief Reload the current line from the file
	/// @param type AssFile::COMMITType
	void OnCommit(int type);

	void UpdateFields(int type, bool repopulate_lists);

	/// Regenerate a dropdown list with the unique values of a dialogue field
	void PopulateList(wxComboBox *combo, boost::flyweight<std::string> AssDialogue::*field);

	/// @brief Enable or disable frame timing mode
	void UpdateFrameTiming(agi::vfr::Framerate const& fps);

	/// Update the character count box for the given text
	void UpdateCharacterCount(std::string const& text);

	/// Call a command the restore focus to the edit box
	void CallCommand(const char *cmd_name);

	void SetDurationField();

	// ---- wheel nudge + adjustment tip ----
	wxWindow *nudge_tip = nullptr;
	wxWindow *nudge_frame = nullptr;
	wxStaticText *nudge_label = nullptr;
	wxWindow *nudge_target = nullptr;
	int nudge_base = 0;
	/// Per-field baseline for the currently active line
	std::map<wxWindow *, int> nudge_bases;
	AssDialogue *nudge_line = nullptr;
	int NudgeBaseFor(wxWindow *field);
	void NudgeEnsureBases();
	std::vector<wxWindow *> NudgeFieldList();
	bool NudgeTargetValid(wxWindow *field) const;
	int nudge_last = 0;
	bool nudge_adjusted = false;
	bool nudge_committing = false;
	bool nudge_dismissing = false;
	int nudge_miss_count = 0;
	bool nudge_alt_down = false;
	bool nudge_status_shown = false;
	wxToolTip *nudge_tip_obj = nullptr;
	void *nudge_tt = nullptr;
	bool nudge_tt_added = false;
	bool nudge_tt_need_fix = false;
	int nudge_tt_want_left = 0;
	int nudge_tt_want_bottom = 0;
	int nudge_tt_last_x = 0;
	int nudge_tt_last_y = 0;
	wxWindow *nudge_tooltip_field = nullptr;
	bool nudge_tooltip_suspended = false;
	wxString nudge_saved_tooltip;
	int nudge_fade = 0;
	int nudge_fade_target = 6;
	bool nudge_fade_bound = false;
	wxTimer nudge_fade_timer;
	wxTimer nudge_track_timer;
	void StartNudgeFade();
	void ApplyNudgeFade();
	void HideNudgeTipFade();
	void DismissNudge();
	void NudgeTrack();
	void NudgeApplyWheel(wxWindow *field, bool up, bool alt);
	void PlaceNudgeTooltip();
	bool NudgeTipReallyVisible();
	void ReanchorNudge();

	void SetupNudgeField(wxWindow *field);
	void StartNudge(wxWindow *field);
	void StopNudge();
	void RefreshNudge();
	void ShowNudgeTip(wxString const &text);
	int NudgeFieldValue(wxWindow *field) const;
	void NudgeSetValue(wxWindow *field, int value);

	SubsTextEditCtrl *edit_ctrl;
	wxTextCtrl *secondary_editor;

public:
	/// @brief Constructor
	/// @param parent Parent window
	SubsEditBox(wxWindow *parent, agi::Context *context);
	~SubsEditBox();
};
