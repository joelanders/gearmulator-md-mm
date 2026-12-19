// mdJucePlugin::SequencerModel: the pattern board's geometry, hit testing, selection, module values and the edits it
// builds, for both machines.
#include "mdSequencerModel.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
	using mdJucePlugin::SequencerModel;
	using HitKind = SequencerModel::HitKind;
	using ValueState = SequencerModel::ValueState;

	constexpr float g_width = 1100.0f;
	constexpr float g_height = 570.0f;

	void require(const bool _condition, const std::string& _message)
	{
		if(!_condition)
			throw std::runtime_error(_message);
	}

	md::RamPatternView makeView(const int _pattern, const uint8_t _length)
	{
		md::RamPatternView view;
		view.pattern = _pattern;
		view.length = _length;
		for(auto& notes : view.notes)
			notes.fill(0xff);
		for(auto& params : view.kit.params)
			params.fill(64);
		return view;
	}

	void addRow(md::RamPatternView& _view, const uint8_t _track, const uint8_t _param)
	{
		auto& row = _view.rows[static_cast<size_t>(_view.rowCount++)];
		row.track = _track;
		row.param = _param;
		row.values.fill(0xff);
	}

	SequencerModel::Hit centreHit(const SequencerModel& _m, const SequencerModel::Rect& _r)
	{
		return _m.hitTest(_r.x + _r.w / 2, _r.y + _r.h / 2);
	}

	void requireCells(const SequencerModel& _m, const std::string& _when)
	{
		for(int t = 0; t < _m.tracks(); ++t)
			for(int s = 0; s < _m.steps(); ++s)
			{
				const auto hit = centreHit(_m, _m.cell(t, s));
				require(hit.kind == HitKind::Cell && hit.track == t && hit.step == s,
					"cell hit " + std::to_string(t) + "/" + std::to_string(s) + " " + _when);
			}
	}

	void testMachinedrum()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		require(!m.hasView() && m.steps() == 16, "no view: 16 steps");
		require(m.hitTest(200, 200).kind == HitKind::None, "no view: nothing to hit in the timeline");

		auto view = makeView(18, 32);	// B03
		view.trigs[0] = 1ull << 0 | 1ull << 4 | 1ull << 8 | 1ull << 16;
		view.trigs[3] = 1ull << 4;
		view.kit.machines[0] = 16;	// TRX-BD
		view.kit.machines[3] = 22;	// TRX-CH: five knobs
		view.kit.machines[5] = 250;	// not a machine the table knows
		view.kit.params[0][17] = 100;
		view.kit.params[0][18] = 64;
		addRow(view, 0, 17);
		view.rows[0].values[16] = 0;
		view.rows[0].values[8] = 30;
		addRow(view, 3, 2);
		view.rows[1].values[4] = 90;
		m.setView(view);

		require(SequencerModel::patternName(m.view().pattern) == "B03", "pattern name");
		require(m.steps() == 32, "steps follow the length");
		require(m.trig(0, 16) && !m.trig(0, 15) && m.locked(0, 16) && !m.locked(0, 0), "trigs and locks");
		require(m.trackName(0) == "TRX-BD" && m.trackName(3) == "TRX-CH" && m.trackName(5) == "Track 6", "track names");
		require(m.trackColour(0) == 0xe39a4c, "TRX colour");
		require(m.base(0, 17) == 100 && m.value(0, 16, 17) == 0 && m.value(0, 0, 17) == 100, "values");

		// Layout: 16 rows leave room for lanes; cells fit beside the module.
		require(m.rowHeight() >= SequencerModel::g_rowMin && m.rowsTop() + 16 * m.rowHeight() + SequencerModel::g_lanesMax
			<= g_height, "rows and lanes fit");
		require(m.stepX(32) <= m.timelineWidth() - SequencerModel::g_right + 0.01f, "cells fit the timeline");
		requireCells(m, "with track 1 selected");
		require(m.hitTest(40, m.rowTop(5) + 5).kind == HitKind::Track, "track label hit");
		require(centreHit(m, m.playButton()).kind == HitKind::PlayButton, "play button hit");
		require(centreHit(m, m.panelButton()).kind == HitKind::PanelButton, "panel button hit");

		// Track 1's lanes: its locked parameter only, between its row and track 2's.
		require(m.lanes().size() == 1 && m.lanes()[0] == 17, "lanes of track 1");
		require(m.laneTop(0) == m.rowTop(0) + m.rowHeight() && m.rowTop(1) == m.laneTop(0) + m.laneHeight(),
			"lane sits under its track");
		const auto laneHit = m.hitTest(m.stepX(8) + 2, m.laneTop(0) + m.laneHeight() / 2);
		require(laneHit.kind == HitKind::Lane && laneHit.step == 8 && laneHit.param == 17 && laneHit.track == 0, "lane hit");
		for(const auto v : {0, 64, 127})
			require(m.laneValueAt(0, m.laneValueY(0, v)) == v, "lane value round trip " + std::to_string(v));
		require(m.laneLabel(17) == "Volume" && m.laneLabel(0) == "Pitch", "lane labels");
		m.selectTrack(3);
		require(m.lanes().size() == 1 && m.lanes()[0] == 2, "lanes of track 4");
		require(m.laneLabel(2) == "Highpass", "lane label from the machine's knob");
		requireCells(m, "with track 4 selected");
		m.selectTrack(0);

		// Selection, as in the mockups.
		m.clickTrig(0, 4, false, false, false);
		require(m.selection() == std::vector<int>{4} && m.anchor() == 4, "click picks a trig");
		m.clickTrig(0, 4, false, false, false);
		require(m.selection().empty(), "second click drops it");
		m.clickTrig(0, 4, false, false, false);
		m.clickTrig(0, 16, true, false, false);
		require(m.selection() == std::vector<int>{4, 16}, "ctrl-click adds");
		m.clickTrig(0, 4, true, false, false);
		require(m.selection() == std::vector<int>{16}, "ctrl-click removes");
		m.clickTrig(0, 0, false, false, false);
		m.clickTrig(0, 16, false, true, false);
		require(m.selection() == std::vector<int>{0, 4, 8, 16} && m.anchor() == 0, "shift-click picks the range");
		m.clickTrig(0, 8, false, false, true);
		require(m.selection().size() == 4, "a picked trig in a lane keeps the selection");
		m.clickTrig(3, 4, false, false, false);
		require(m.selectedTrack() == 3 && m.selection() == std::vector<int>{4}, "a trig on another track selects it");
		m.selectTrack(0);
		require(m.selection().empty(), "selecting a track clears the selection");

		// A band picks every trig whose cell it touches, and adds to what is kept.
		m.sweep(0, 3.5f, 8.2f, {}, -1);
		require(m.selection() == std::vector<int>{4, 8} && m.anchor() == 4 && m.band(), "sweep");
		m.sweep(0, 15.9f, 16.1f, {0}, 0);
		require(m.selection() == std::vector<int>{0, 16}, "sweep keeps");
		m.endSweep();
		require(!m.band(), "band ends");

		// The module: three groups, the machine's knob names, values and their state.
		require(m.pages() == 1 && m.groups().size() == 3, "MD module groups");
		require(centreHit(m, m.number(17)).kind == HitKind::Number && centreHit(m, m.number(17)).param == 17,
			"number hit");
		require(m.numberLabel(0) == "Pitch" && m.numberLabel(17) == "Volume", "number labels");
		m.selectTrack(3);
		require(!m.number(4).empty() && m.number(5).empty(), "a machine's missing knobs are not shown");
		m.selectTrack(0);
		require(m.valueState(17) == ValueState::Base && m.valueRangeText(17) == "100", "no selection: kit value");
		m.clickTrig(0, 4, false, false, false);
		require(m.valueState(17) == ValueState::Unlocked, "unlocked trig");
		m.clickTrig(0, 16, true, false, false);
		require(m.valueState(17) == ValueState::SomeLocked && m.valueRangeText(17) == "0\xe2\x80\x93" "100",
			"some locked: a range");
		require(m.selectionText() == "B03, 2 trigs", "chip for two trigs");
		require(centreHit(m, m.chip()).kind == HitKind::Chip, "chip hit while trigs are selected");
		m.clickTrig(0, 16, false, false, false);
		require(m.valueState(17) == ValueState::Locked && m.selectionText() == "B03 step 17", "locked");
		require(m.valueText(18, 64) == "0" && m.valueText(18, 0) == "\xe2\x88\x92" "64", "pan is bipolar");

		// Edits: locks go on trigs only, and clamp; unlocks need a lock.
		require(!m.lockEdit(0, 1, 17, 50), "no lock without a trig");
		const auto lock = m.lockEdit(0, 4, 17, 200);
		require(lock && lock->kind == md::RamEdit::Kind::Lock && lock->value == 127 && lock->pattern == 18
			&& lock->param == 17, "lock edit");
		require(!m.unlockEdit(0, 4, 17) && m.unlockEdit(0, 16, 17), "unlock needs a lock");
		require(SequencerModel::paramName(md::MachineModel::Machinedrum, 17) == "Volume", "MD param 17 is volume");

		// A trig taken away on the machine leaves the selection; another pattern clears it.
		m.clickTrig(0, 4, false, false, false);
		m.clickTrig(0, 8, true, false, false);
		view.trigs[0] &= ~(1ull << 8);
		m.setView(view);
		require(m.selection() == std::vector<int>{4}, "removed trig leaves the selection");
		view.pattern = 19;
		m.setView(view);
		require(m.selection().empty(), "another pattern clears the selection");
	}

	void testMonomachine()
	{
		SequencerModel m(md::MachineModel::Monomachine, g_width, g_height);
		auto view = makeView(0, 16);
		view.trigs[1] = 1ull << 2 | 1ull << 10;
		view.notes[1][2] = 0x24;
		view.notes[1][10] = 0x2b;
		view.kit.machines[0] = 4;	// SWAVE-SAW: no knob D
		m.setView(view);

		require(m.tracks() == 6 && m.rowHeight() == SequencerModel::g_rowMax, "six full-height rows");
		requireCells(m, "on the MM");
		require(m.trackName(0) == "SWAVE-SAW" && m.trackName(1) == "GND-GND", "MM track names");

		// A new trig takes the note of the track's trig before it, wrapping round the pattern.
		require(m.trigEdit(1, 12, true).note == 0x2b, "note from the trig before");
		require(m.trigEdit(1, 5, true).note == 0x24, "note from the trig before, earlier");
		require(m.trigEdit(1, 0, true).note == 0x2b, "note wraps round the pattern");
		require(m.trigEdit(4, 3, true).note == 0x30, "default note on an empty track");

		// Two pages: synth, amp, filter and effects, then the LFOs.
		require(m.pages() == 2 && m.groups().size() == 4, "MM sound page");
		require(m.groupTop(3) + SequencerModel::g_groupHeader + 2 * SequencerModel::g_numberHeight <= g_height,
			"MM groups fit");
		require(m.numberLabel(13) == "Volume" && SequencerModel::paramName(md::MachineModel::Monomachine, 13)
			== "Amp volume", "amp volume");
		require(m.number(3).empty() && !m.number(4).empty(), "SWAVE-SAW has no knob D");
		require(centreHit(m, m.pageTab(1)).kind == HitKind::PageTab && centreHit(m, m.pageTab(1)).page == 1,
			"page tab hit");
		m.setPage(1);
		require(m.groups().size() == 3 && m.number(13).empty() && centreHit(m, m.number(39)).param == 39,
			"MM LFO page");
		require(m.numberLabel(39) == "Depth" && m.laneLabel(39) == "LFO 1 depth", "LFO names");
		require(SequencerModel::paramName(md::MachineModel::Monomachine, 56).empty(), "MM 56 is not lockable");
		require(m.valueText(14, 0) == "\xe2\x88\x92" "64", "amp pan is bipolar");
	}
}

int main()
{
	try
	{
		testMachinedrum();
		testMonomachine();
		std::cout << "mdSequencerModelTest: PASS\n";
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::cerr << "mdSequencerModelTest: " << _e.what() << '\n';
		return 1;
	}
}
