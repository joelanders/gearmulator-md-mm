#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "mdLib/mdrambridge.h"

namespace mdJucePlugin
{
	struct MachineInfo;

	// The pattern board: a plugin-native view of the pattern being played, drawn over the hardware panel. A top bar,
	// the timeline (tracks as rows, each trig as a one-step cell, lock lanes under the selected track) and a module
	// with the parameter values of the selected trigs. It reads and edits the pattern through md::RamBridge.
	//
	// Selection follows the mockups: a click picks a trig, cmd/ctrl-click adds or removes one, shift-click picks a
	// range, and a sideways drag sweeps a band over a track. Lock edits move every selected trig by the same amount.
	//
	// Geometry is in dp from the board's top left. Free of RmlUi and JUCE, so it can be tested on its own.
	class SequencerModel
	{
	public:
		static constexpr float g_topBar = 44.0f;
		static constexpr float g_moduleWidth = 320.0f;
		static constexpr float g_ruler = 30.0f;
		static constexpr float g_gutter = 96.0f;
		static constexpr float g_right = 16.0f;
		static constexpr float g_bottom = 8.0f;
		static constexpr float g_rowMax = 52.0f;
		static constexpr float g_rowMin = 18.0f;
		static constexpr float g_laneMax = 40.0f;
		static constexpr float g_lanesMax = 120.0f;	// lanes share this height; rows leave room for it
		static constexpr float g_number = 72.0f;	// module: a value's width
		static constexpr float g_numberHeight = 40.0f;
		static constexpr float g_groupHeader = 18.0f;
		static constexpr float g_groupGap = 8.0f;
		static constexpr uint8_t g_maxValue = 127;

		struct Rect
		{
			float x = 0, y = 0, w = 0, h = 0;
			bool contains(const float _x, const float _y) const { return _x >= x && _x < x + w && _y >= y && _y < y + h; }
			bool empty() const { return w <= 0 || h <= 0; }
		};

		enum class HitKind
		{
			None,
			PlayButton,
			PanelButton,
			PageTab,
			Chip,		// the selection chip in the module: clears the selection
			Number,		// a parameter value in the module
			Track,		// a track's name
			Cell,		// a track's step
			Lane		// a lock lane's step, on the selected track
		};

		struct Hit
		{
			HitKind kind = HitKind::None;
			int track = -1;
			int step = -1;
			int lane = -1;
			int param = -1;
			int page = -1;
		};

		// A parameter group in the module: a heading and the eight parameters from _first on.
		struct Group
		{
			std::string name;
			int first = 0;
		};

		enum class ValueState
		{
			Unknown,
			Base,		// no trig selected: the kit's value
			Unlocked,	// the selected trigs play the kit's value
			SomeLocked,
			Locked
		};

		struct Band
		{
			int track = -1;
			float from = 0, to = 0;	// in steps
		};

		SequencerModel(md::MachineModel _model, float _width, float _height);

		md::MachineModel model() const { return m_model; }
		int tracks() const { return m_tracks; }
		float width() const { return m_width; }
		float height() const { return m_height; }

		void setView(const md::RamPatternView& _view);
		const md::RamPatternView& view() const { return m_view; }
		bool hasView() const { return m_view.pattern >= 0; }
		void setStep(const int _step, const bool _playing) { m_step = _step; m_playing = _playing; }
		int playStep() const { return m_playing ? m_step : -1; }

		// Pattern content.
		int steps() const;	// the pattern's length, 1 to 64
		bool trig(int _track, int _step) const;
		bool locked(int _track, int _step) const;
		std::optional<uint8_t> lock(int _track, int _step, int _param) const;
		int base(int _track, int _param) const;	// the kit's value, or -1
		int value(int _track, int _step, int _param) const;	// the lock, else the kit's value, or -1
		int lockCount() const { return m_view.rowCount; }
		int lockLimit() const { return m_layout.lockRows; }

		// Names. Synthesis parameters take the knob names of the track's machine.
		std::string trackName(int _track) const;	// the machine, as in "TRX-BD", or "Track 1"
		std::string kitName() const;
		std::string laneLabel(int _param) const;	// the full name, as a lane shows it
		std::string numberLabel(int _param) const;	// the name within its group, as the module shows it
		std::string valueText(int _param, int _value) const;
		uint32_t trackColour(int _track) const;	// 0xrrggbb, by machine family

		// Selection: the selected track, and trigs on it.
		int selectedTrack() const { return m_selected; }
		void selectTrack(int _track);
		const std::vector<int>& selection() const { return m_selection; }
		bool isSelected(int _step) const;
		int anchor() const { return m_anchor; }
		void clearSelection();
		// A click on the trig at _step: _add (cmd/ctrl) adds or removes it, _range (shift) picks the track's trigs
		// from the anchor to it. A plain click picks it alone, and a second one drops it; in a lock lane a click on a
		// trig that is already picked keeps the selection, so all of it can be dragged.
		void clickTrig(int _track, int _step, bool _add, bool _range, bool _inLane);
		// Sweeping a band over a track: picks _keep plus every trig whose cell the band touches.
		void sweep(int _track, float _from, float _to, const std::vector<int>& _keep, int _anchor);
		void endSweep() { m_band.reset(); }
		const std::optional<Band>& band() const { return m_band; }

		// The selected track's lanes: its locked parameters, in order.
		const std::vector<uint8_t>& lanes() const { return m_lanes; }

		// Module: the pages (the MM has two, the MD one) and the groups on the current page.
		int pages() const;
		int page() const { return m_page; }
		void setPage(int _page);
		std::string pageName(int _page) const;
		std::vector<Group> groups() const;
		ValueState valueState(int _param) const;
		std::string valueRangeText(int _param) const;	// one value, or the range over the selection
		std::string selectionText() const;	// what the module's chip says, as in "A01 step 5"

		// Geometry.
		float timelineWidth() const { return m_width - g_moduleWidth; }
		float stepsWidth() const { return timelineWidth() - g_gutter - g_right; }
		float stepWidth() const;
		float stepX(int _step) const;
		float stepAt(float _x) const;	// in steps, clamped to the pattern
		float rowHeight() const;
		float laneHeight() const;
		float rowTop(int _track) const;
		float rowsTop() const { return g_topBar + g_ruler; }
		float rowsBottom() const;
		float laneTop(int _lane) const;
		float laneValueY(int _lane, int _value) const;
		int laneValueAt(int _lane, float _y) const;
		Rect cell(int _track, int _step) const;		// the step's whole column in the row
		Rect trigRect(int _track, int _step) const;	// a trig, as drawn
		Rect playButton() const;
		Rect panelButton() const;
		Rect chip() const;
		Rect pageTab(int _page) const;
		Rect number(int _param) const;		// empty where the current page does not show it
		float groupTop(int _group) const;
		Hit hitTest(float _x, float _y) const;

		// Edits for the bridge.
		md::RamEdit trigEdit(int _track, int _step, bool _on) const;
		// A lock goes on a step with a trig only, as on the machine.
		std::optional<md::RamEdit> lockEdit(int _track, int _step, int _param, int _value) const;
		std::optional<md::RamEdit> unlockEdit(int _track, int _step, int _param) const;

		static std::string paramName(md::MachineModel _model, int _param);
		static std::string patternName(int _pattern);

	private:
		const MachineInfo* machine(int _track) const;
		void updateLanes();
		uint8_t noteFor(int _track, int _step) const;
		bool bipolar(int _param) const;
		bool shown(int _param) const;

		const md::MachineModel m_model;
		const md::RamBridgeLayout& m_layout;
		const int m_tracks;
		const float m_width;
		const float m_height;
		md::RamPatternView m_view;
		int m_step = -1;
		bool m_playing = false;
		int m_selected = 0;
		std::vector<int> m_selection;
		int m_anchor = -1;
		std::optional<Band> m_band;
		std::vector<uint8_t> m_lanes;
		int m_page = 0;
	};
}
