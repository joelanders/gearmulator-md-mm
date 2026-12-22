// mdJucePlugin::SequencerModel: the pattern board's selection across tracks, open tracks and their layout, the menu that
// chooses what they show, hit testing, values and the edits it plans, and the patterns it shows, for both machines.
#include "mdSequencerModel.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
	using mdJucePlugin::SequencerModel;
	using HitKind = SequencerModel::HitKind;
	using Trig = SequencerModel::Trig;
	using Mark = SequencerModel::Mark;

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

	// MM trig blocks: the amp trigs are the pattern's trigs.
	void mmBit(md::RamPatternView& _view, const md::RamMmTrig _block, const int _track, const int _step)
	{
		const auto t = static_cast<size_t>(_track);
		auto& bits = _block == md::RamMmTrig::Amp ? _view.trigs[t] : _view.mmTrigs[static_cast<size_t>(_block)][t];
		bits |= 1ull << _step;
	}

	// An MM trig as the trig keys place it: all three parts and the note trig, with its note.
	void mmTrig(md::RamPatternView& _view, const int _track, const int _step, const uint8_t _note)
	{
		for(const auto b : {md::RamMmTrig::Amp, md::RamMmTrig::Filter, md::RamMmTrig::Lfo, md::RamMmTrig::Note})
			mmBit(_view, b, _track, _step);
		_view.notes[static_cast<size_t>(_track)][static_cast<size_t>(_step)] = _note;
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
		{
			if(_m.rowTop(t) < _m.rowsTop() || _m.rowTop(t) + _m.rowHeight() > _m.height())
				continue;
			for(int s = 0; s < _m.steps(); ++s)
			{
				const auto hit = centreHit(_m, _m.cell(t, s));
				require(hit.kind == HitKind::Cell && hit.track == t && hit.step == s,
					"cell hit " + std::to_string(t) + "/" + std::to_string(s) + " " + _when);
			}
		}
	}

	std::vector<Trig> trigs(std::initializer_list<Trig> _t) { return _t; }

	// Tracks 1 to 5: TRX-BD with locks on volume; three toms (TRX-XC, TRX-XT twice) with pitch locks; a hat.
	md::RamPatternView busyView()
	{
		auto view = makeView(18, 32);	// B03
		view.trigs[0] = 1ull << 0 | 1ull << 4 | 1ull << 8 | 1ull << 16;
		view.trigs[1] = 1ull << 3 | 1ull << 11;
		view.trigs[2] = 1ull << 6 | 1ull << 14;
		view.trigs[3] = 1ull << 0 | 1ull << 8;
		view.trigs[4] = 1ull << 4;
		view.kit.machines[0] = 16;	// TRX-BD
		view.kit.machines[1] = 27;	// TRX-XC
		view.kit.machines[2] = 18;	// TRX-XT
		view.kit.machines[3] = 18;	// TRX-XT
		view.kit.machines[4] = 22;	// TRX-CH: five knobs
		view.kit.machines[5] = 250;	// not a machine the table knows
		view.kit.params[0][17] = 100;
		addRow(view, 0, 17);
		view.rows[0].values[16] = 0;
		view.rows[0].values[8] = 30;
		addRow(view, 1, 0);
		view.rows[1].values[3] = 90;
		addRow(view, 4, 2);
		view.rows[2].values[4] = 90;
		return view;
	}

	void testNamesAndContent()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		require(!m.hasView() && m.steps() == 16, "no view: 16 steps");
		require(m.hitTest(200, 200).kind == HitKind::None, "no view: nothing to hit in the timeline");

		m.setView(busyView());
		require(SequencerModel::patternName(m.view().pattern) == "B03", "pattern name");
		require(m.steps() == 32, "steps follow the length");
		require(m.trig(0, 16) && !m.trig(0, 15) && m.lock(0, 16, 17) && !m.lock(0, 0, 17), "trigs and locks");
		require(m.trackName(0) == "TRX-BD" && m.trackName(1) == "TRX-XC" && m.trackName(5) == "Track 6", "track names");
		require(m.trackColour(0) == m.autoColour(0) && m.trackColour(0) != m.trackColour(1), "a colour per track");
		require(m.base(0, 17) == 100 && m.value(0, 16, 17) == 0 && m.value(0, 0, 17) == 100, "values");
		require(m.label(0, 17) == "Volume" && m.label(0, 0) == "Pitch" && m.label(4, 2) == "Highpass", "labels");
		require(m.label(4, 5).empty() && m.label(5, 0) == "Synth A", "a machine's unused knobs have no name");
		require(m.slots(4, 0).size() == 5 && m.slots(0, 1).size() == 8, "slots");
		require(m.lockedParams(0) == std::vector<uint8_t>{17} && m.hasLocks(1, 0) && !m.hasLocks(1, 1), "locked params");
		require(m.valueText(18, 64) == "0" && m.valueText(18, 0) == "\xe2\x88\x92" "64", "pan is bipolar");
		require(m.rangeText(17, 30, 100) == "30\xe2\x80\x93" "100", "range text");
		require(SequencerModel::paramName(md::MachineModel::Machinedrum, 17) == "Volume", "MD param 17 is volume");
	}

	void testSelection()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		auto view = busyView();
		m.setView(view);
		require(m.picked().empty() && m.pickedSliders().empty(), "nothing selected to begin with");

		// Trigs, on any track.
		m.clickCell(0, 4, false, false);
		require(m.picked() == trigs({{0, 4}}), "click picks a trig");
		m.clickCell(0, 4, false, false);
		require(m.picked() == trigs({{0, 4}}), "a second click keeps it");
		m.clickCell(2, 6, true, false);
		require(m.picked() == trigs({{0, 4}, {2, 6}}), "cmd-click adds across tracks");
		m.clickCell(0, 4, true, false);
		require(m.picked() == trigs({{2, 6}}), "cmd-click drops one");
		m.clickCell(0, 0, false, false);
		m.clickCell(3, 8, false, true);
		require(m.picked() == trigs({{0, 0}, {0, 4}, {0, 8}, {1, 3}, {2, 6}, {3, 0}, {3, 8}}),
			"shift-click picks the rectangle from the anchor");
		m.clickCell(1, 20, false, false);
		require(m.picked().empty(), "a click on an empty step clears the trigs");
		m.clickCell(1, 3, false, false);
		m.clickCell(1, 20, true, false);
		require(m.picked() == trigs({{1, 3}}), "cmd-click on an empty step keeps the selection");
		// Once a trig is made nothing is picked, also when the machine shows it, so a slider turns the kit.
		m.trigMade(1, 20);
		require(m.picked().empty(), "a trig made clears the selection");
		{
			auto with = view;
			with.trigs[1] |= uint64_t{1} << 20;
			m.setView(with);
			require(m.trig(1, 20) && m.picked().empty(), "a trig made stays unpicked");
			m.setView(view);
		}

		// A band over tracks 1 to 3, steps 3 to 8, picks their trigs in it.
		const auto y0 = m.rowTop(0) + 2, y1 = m.rowTop(2) + 2;
		m.sweep({m.stepX(3) + 2, y0, m.stepX(8) + 2, y1}, {});
		require(m.picked() == trigs({{0, 4}, {0, 8}, {1, 3}, {2, 6}}) && m.band(), "sweep");
		m.sweep({m.stepX(16) + 2, y0, m.stepX(16) + 4, y0}, m.picked());
		require(m.picked().size() == 5 && m.isPicked(0, 16), "a sweep with cmd keeps the selection");
		m.endSweep();
		require(!m.band(), "band ends");

		// A track's name is its machines' button, and picks nothing.
		require(m.hitTest(40, m.rowTop(2) + 5).kind == HitKind::Machine && m.picked().size() == 5, "name hit");

		// A trig taken away on the machine leaves the selection; another pattern clears the trigs, not the sliders.
		m.toggleTrack(0, false);
		m.clickSlider(0, 17, false);
		m.clickCell(0, 4, false, false);
		m.clickCell(0, 8, true, false);
		view.trigs[0] &= ~(1ull << 8);
		m.setView(view);
		require(m.picked() == trigs({{0, 4}}), "removed trig leaves the selection");
		view.pattern = 19;
		m.setView(view);
		require(m.picked().empty() && m.isSliderPicked(0, 17), "another pattern clears the trigs");
	}

	void testOpenTracks()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		m.setView(busyView());
		require(m.rowHeight() == SequencerModel::g_rowMax && m.maxScroll() == 0, "closed rows at full height");
		require(m.stepX(32) <= m.timelineWidth() - m.rightWidth() + 0.01f, "cells fit the timeline");
		requireCells(m, "all closed");
		require(centreHit(m, m.playButton()).kind == HitKind::PlayButton, "play button hit");
		require(centreHit(m, m.panelButton()).kind == HitKind::PanelButton, "panel button hit");
		const auto r0 = m.rowTop(0) + 5;
		require(m.hitTest(10, r0).kind == HitKind::Fold && m.hitTest(40, r0).kind == HitKind::Machine, "fold and name");
		require(m.hitTest(m.choiceX(), r0).kind == HitKind::Choice, "sliders");
		require(m.choiceX() > m.stepX(32) && m.choiceX() < m.timelineWidth()
			&& m.hitTest(m.timelineWidth() + 40, r0).kind == HitKind::None, "the sliders sit at the row's end");

		// Opening a track: its locks as lanes, and the page of sliders shown, at first its machine's own.
		m.toggleTrack(0, false);
		require(m.trackView(0).open && m.lanes(0) == std::vector<uint8_t>{17} && m.showsPage(0) && !m.showsPage(1)
			&& m.pages(0).size() == 1 && m.pages(0)[0].group == 0, "track 1 opens on its locks and its synthesis page");
		m.toggleTrack(3, false);
		require(m.lanes(3).empty() && m.pages(3).size() == 1 && m.pages(3)[0].sliders.size() == 7,
			"a track without locks opens on its machine's page");
		require(m.pagesHeight(3) == 7 + 2 * SequencerModel::g_pageRow, "seven sliders in two rows, named by their tab");
		require(m.marksHeight(0) == 0, "marks hidden until chosen");
		const auto marksOn = [&](const int _track, const bool _on)
		{
			auto v = m.trackView(_track);
			v.marks = _on;
			m.setTrackView(_track, v);
		};
		marksOn(0, true);
		require(m.marksHeight(0) == 3 * SequencerModel::g_markRow && m.pages(0).size() == 1 && m.marksHeight(1) == 0,
			"an open track's marks, on it alone");
		require(m.hitTest(m.markCell(0, 1, 5).x + 2, m.markCell(0, 1, 5).y + 2) == SequencerModel::Hit{
			HitKind::Mark, 0, 5, static_cast<int>(Mark::Slide)}, "a mark's step");
		require(m.hitTest(m.markAllRect(0, 2).x + 2, m.markAllRect(0, 2).y + 2).kind == HitKind::MarkAll,
			"swing's switch to the pattern's steps");
		require(m.rowTop(1) == m.rowTop(0) + std::max(2 * m.rowHeight() + m.marksHeight(0), m.pagesHeight(0)),
			"a track takes its row, marks and lanes, or its pages");
		marksOn(0, false);
		require(m.marksHeight(0) == 0 && m.trackView(0).open, "marks hidden again");
		require(m.trackBottom(3) - m.rowTop(3) == std::max(m.pagesHeight(3), m.rowHeight() + m.marksHeight(3)),
			"a track without lanes takes its row and marks, or its page");
		requireCells(m, "two open");

		// Lanes, their sliders and pages are hit where they are drawn.
		const auto lt = m.laneTop(0, 0);
		const auto laneHit = m.hitTest(m.stepX(8) + 2, lt + m.laneHeight() / 2);
		require(laneHit.kind == HitKind::Lane && laneHit.step == 8 && laneHit.param == 17 && laneHit.track == 0, "lane hit");
		require(m.hitTest(m.stepX(9) + 2, lt + 5).kind == HitKind::None, "no trig, no segment");
		require(m.hitTest(50, lt + 5).kind == HitKind::None, "nothing beside a lane");
		for(const auto v : {0, 64, 127})
			require(m.laneValueAt(lt, m.laneValueY(lt, v)) == v, "lane value round trip " + std::to_string(v));
		const auto slider = m.sliderRect(0, 0);
		require(slider.x == m.sliderX() && slider.x > m.stepX(32) && slider.right() < m.timelineWidth() && slider.y > lt
			&& slider.bottom() < lt + m.laneHeight(), "a slider at the lane's end");
		const auto sliderHit = centreHit(m, slider);
		require(sliderHit.kind == HitKind::Slider && sliderHit.track == 0 && sliderHit.param == 17, "lane slider hit");
		require(m.hitTest(m.stepX(32) + 2, lt + 2) == sliderHit, "the lane's end around the slider is the slider too");
		require(m.sliderRect(0, 1).empty(), "one lane, one slider");
		// A page's sliders sit where the knobs are: knob F second on the bottom row, under knob B.
		const auto page = m.pages(3)[0];
		const auto r5 = page.sliders[5].rect;
		const auto pageHit = centreHit(m, r5);
		require(pageHit.kind == HitKind::Slider && pageHit.track == 3 && pageHit.param == 5, "page slider hit");
		const auto r1 = page.sliders[1].rect;
		require(page.sliders[1].param == 1 && r5.x == r1.x && r5.y == r1.y + SequencerModel::g_pageRow
			&& page.panel.right() < m.width(), "a slider where its knob is");
		require(m.hitTest(r5.x + 2 * (r5.w + SequencerModel::g_sliderGap) + r5.w / 2, r5.y + r5.h / 2).kind
			== HitKind::None, "no eighth slider");

		// Closing keeps the choice; opening again brings it back. Alt opens every track.
		m.toggleTrack(0, false);
		require(!m.trackView(0).open && m.lanes(0).empty() && m.pages(0).empty()
			&& m.trackView(0).lanes == std::vector<uint8_t>{17}, "closed");
		m.toggleTrack(0, true);
		require(m.trackView(0).open && m.lanes(0) == std::vector<uint8_t>{17}, "reopened as it was");
		for(int t = 0; t < m.tracks(); ++t)
			require(m.trackView(t).open, "alt opens all");
		require(m.rowHeight() < SequencerModel::g_rowMax && m.maxScroll() == 0, "rows shrink to fit");
		// Every page too: rows at their least, then the board scrolls.
		m.clickPage(1, true);
		m.clickPage(2, true);
		require(m.rowHeight() == SequencerModel::g_rowMin && m.maxScroll() > 0, "rows shrink, then the board scrolls");
		const auto before = m.rowTop(10);
		m.scrollBy(40);
		require(m.scroll() == 40 && m.rowTop(10) == before - 40 && !m.scrollThumb().empty(), "scrolling");
		requireCells(m, "scrolled");
		m.scrollBy(1e6f);
		require(m.scroll() == m.maxScroll() && m.contentBottom() == m.rowsBottom(), "scrolls to the end");
		m.toggleTrack(0, true);
		require(m.maxScroll() == 0 && m.scroll() == 0, "closing all ends the scroll");

		// A track opens alone, whatever is picked.
		m.clickCell(1, 3, false, false);
		m.clickCell(2, 6, true, false);
		m.toggleTrack(2, false);
		require(!m.trackView(1).open && m.trackView(2).open && !m.trackView(3).open, "a track opens alone");

		// What tracks show survives a save and a load, and so do the pages.
		marksOn(2, true);
		m.clickPage(0, true);
		const auto saved = m.saveTracks();
		SequencerModel n(md::MachineModel::Machinedrum, g_width, g_height);
		n.setView(busyView());
		const auto revision = n.tracksRevision();
		n.loadTracks(saved);
		require(n.tracksRevision() != revision, "a load changes the revision");
		for(int t = 0; t < m.tracks(); ++t)
			require(n.trackView(t) == m.trackView(t), "track " + std::to_string(t + 1) + " restored");
		require(n.shownPages() == std::vector<uint8_t>{1, 2} && n.trackView(2).marks, "pages and marks restored");
		// Pages per track, as kept before, are let go.
		n.loadTracks("3 1 0,99,x,17 2,9\n4 1 18\n99 1 - -\nnonsense\np 9\n");
		require(n.trackView(3).lanes == std::vector<uint8_t>{0, 17} && !n.trackView(3).marks
			&& n.trackView(4).lanes == std::vector<uint8_t>{18} && !n.trackView(1).open
			&& n.shownPages() == std::vector<uint8_t>{0}, "a load skips what it cannot read");
	}

	void testMenu()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		m.setView(busyView());
		const auto choice = m.hitTest(m.choiceX(), m.rowTop(2) + 5);
		require(choice.kind == HitKind::Choice && choice.track == 2, "sliders hit");
		m.openMenu(choice.track, choice.bottom, true);
		require(m.menuOpen() && m.menuTitle() == "TRX-XT, track 3", "menu for one track");
		const auto r = m.menuRect();
		require(r.right() <= m.choiceX() + 0.01f && r.y >= choice.bottom && r.bottom() <= m.height(), "menu placement");
		const auto columns = m.menuColumns();
		require(columns.size() == 3 && columns[0].items.size() == 7 && columns[1].items.size() == 8, "menu columns");
		require(m.hitTest(r.x - 5, r.y + 5).kind == HitKind::MenuOutside, "outside the menu");
		require(m.hitTest(r.x + 10, r.y + 10).kind == HitKind::MenuInside, "inside the menu");

		// A parameter's row toggles its lane, with the slider at its end: the track opens with it.
		const auto& decay = columns[0].items[1];
		const auto hit = centreHit(m, decay.row);
		require(hit.kind == HitKind::MenuToggle && hit.param == 1 && hit.group < 0, "row toggle hit");
		m.chooseParam(1);
		require(m.trackView(2).open && m.lanes(2) == std::vector<uint8_t>{1} && m.menuShows(1)
			&& !m.sliderRect(2, 0).empty(), "a lane chosen");
		m.chooseParam(1);
		require(m.trackView(2).open && m.trackView(2).lanes.empty(), "chosen again, it goes, and the track stays open");

		// A heading only names its column. The row over the columns shows the marks.
		require(centreHit(m, columns[1].heading.row).kind == HitKind::MenuInside, "a heading is no toggle");
		require(centreHit(m, m.menuMarks()).kind == HitKind::MenuMarks
			&& m.menuMarks().bottom() <= columns[0].heading.row.y, "the marks' row, over the columns");
		m.chooseParam(1);
		m.chooseMarks();
		require(m.marksHeight(2) > 0 && m.menuShowsMarks() && m.menuShows(1), "the marks, beside the lane");
		m.toggleTrack(2, false);
		require(!m.menuShowsMarks() && !m.menuShows(1), "a closed track shows nothing");
		m.chooseMarks();
		require(m.trackView(2).open && m.marksHeight(2) > 0 && m.trackView(2).lanes.empty(),
			"a closed track opens with what is chosen alone");
		m.chooseMarks();
		require(m.marksHeight(2) == 0 && m.trackView(2).open, "chosen again, they go");
		// A track opened once keeps the lanes chosen for it, even none.
		m.closeMenu();
		m.openMenu(0, m.rowTop(0) + m.rowHeight(), true);
		m.chooseParam(17);
		m.chooseParam(17);
		m.closeMenu();
		m.toggleTrack(0, false);
		m.toggleTrack(0, false);
		require(m.trackView(0).open && m.lanes(0).empty(), "no lanes, as chosen");
		m.toggleTrack(0, false);
		m.toggleTrack(2, false);

		m.clickCell(1, 3, false, false);
		m.clickCell(2, 6, true, false);
		m.openMenu(1, m.laneTop(1, 0), false);
		require(m.menuTitle() == "TRX-XC, track 2" && m.menuTracks() == std::vector<int>{1}
			&& m.menuRect().x < m.timelineWidth() / 2, "the menu is its track's, whatever is picked");
		m.closeMenu();
		for(const auto t : {1, 4})
		{
			m.openMenu(t, m.rowTop(t) + m.rowHeight(), true);
			m.chooseParam(17);
			require(m.menuLit(t) && !m.menuLit(0), "the menu lights its track's labels");
			m.closeMenu();
		}
		require(m.lanes(1) == std::vector<uint8_t>{17} && m.lanes(4) == std::vector<uint8_t>{17}, "volume on both");
		m.toggleTrack(1, false);
		m.toggleTrack(4, false);

		// The ruler's row stands for every track: its triangle and its sliders icon, each over the rows'.
		const auto cy = SequencerModel::g_topBar + SequencerModel::g_ruler / 2;
		const auto fold = m.hitTest(10, cy);
		const auto all = m.hitTest(m.choiceX(), cy);
		require(fold.kind == HitKind::Fold && fold.track == -1 && all.kind == HitKind::Choice && all.track == -1
			&& m.hitTest(m.stepX(4), cy).kind == HitKind::None, "the ruler's controls");
		m.toggleTrack(-1, false);
		require(m.allOpen(), "the ruler's arrow opens every track");
		m.toggleTrack(-1, false);
		require(!m.trackView(0).open && !m.trackView(1).open && !m.trackView(15).open, "and closes them");
		m.openMenu(all.track, all.bottom, true);
		require(m.menuTitle() == "All tracks" && m.menuTracks().size() == 16 && m.menuLit(9)
			&& m.menuColumns()[0].items.size() == 8 && m.menuRect().right() <= m.choiceX() + 0.01f, "the menu for all");
		m.chooseParam(17);
		auto lanesEverywhere = true;
		for(int t = 0; t < m.tracks(); ++t)
			lanesEverywhere = lanesEverywhere && m.trackView(t).open && m.lanes(t) == std::vector<uint8_t>{17};
		require(lanesEverywhere && m.menuShows(17), "a lane on every track");
		m.chooseParam(17);
		require(!m.menuShows(17) && m.lanes(5).empty(), "and off every track");
		m.closeMenu();
	}

	void testEdits()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		auto view = busyView();
		view.kit.params[1][0] = 50;
		view.kit.params[2][0] = 60;
		view.kit.params[4][17] = 90;
		m.setView(view);

		// Nothing selected: a slider is its track's kit value.
		const auto st = m.sliderState(0, 17);
		require(!st.selected && st.lo == 100 && st.hi == 100, "kit slider state");
		auto plan = m.sliderPlan(0, 17);
		require(plan.size() == 1 && plan[0].track == 0 && plan[0].kit == 100 && plan[0].steps.empty(), "kit plan");

		// Trigs picked on two toms, and the three toms' pitch sliders: locks on two, the kit value on the third. The
		// hat has no pitch slider to pick, and a slider that does not show is not picked.
		for(const auto t : {1, 2, 3})
			m.toggleTrack(t, false);
		m.clickCell(1, 3, false, false);
		m.clickCell(2, 6, true, false);
		m.clickSlider(1, 0, false);
		m.clickSlider(2, 0, true);
		m.clickSlider(3, 0, true);
		m.clickSlider(4, 0, true);
		m.clickSlider(5, 17, true);
		require(m.pickedSliders() == std::vector<SequencerModel::SliderPick>{{1, 0}, {2, 0}, {3, 0}},
			"the toms' pitch sliders picked");
		require(m.sliderPlan(2, 1).size() == 1 && m.sliderPlan(2, 1)[0].param == 1, "a slider not picked moves alone");
		plan = m.sliderPlan(1, 0);
		require(plan.size() == 3, "pitch reaches the three toms");
		require(plan[0].track == 1 && plan[0].param == 0 && plan[0].steps == std::vector<int>{3}
			&& plan[0].start == std::vector<int>{90} && plan[0].kit < 0, "a lock where a trig is picked");
		require(plan[1].track == 2 && plan[1].start == std::vector<int>{60}, "the kit's value where it has no lock");
		require(plan[2].track == 3 && plan[2].kit == 64 && plan[2].steps.empty(), "the kit where no trig is picked");
		const auto ks = m.sliderState(1, 0);
		require(ks.selected && ks.locked && ks.lo == 90 && ks.hi == 90, "slider over the picked trig");
		require(m.sliderUnlocks(1, 0) == std::vector<std::pair<SequencerModel::Trig, int>>{{{1, 3}, 0}},
			"only locks are cleared");

		// Any sliders move together: the kick's volume joins the toms' pitch.
		m.toggleTrack(0, false);
		m.clickSlider(0, 17, true);
		plan = m.sliderPlan(3, 0);
		require(plan.size() == 4 && plan[0].track == 0 && plan[0].param == 17 && plan[0].kit == 100
			&& plan[3].track == 3 && plan[3].param == 0, "volume and pitch in one plan");

		// Lanes: a picked trig moves every picked trig whose parameter has its name; another, itself.
		require(m.lanePairs(1, 3, 0) == trigs({{1, 3}, {2, 6}}), "lane pairs on a picked trig");
		require(m.lanePairs(1, 11, 0) == trigs({{1, 11}}), "a trig that is not picked moves alone");
		const auto lp = m.lanePlan(1, 3, 0);
		require(lp.size() == 2 && lp[1].track == 2 && lp[1].steps == std::vector<int>{6}, "lane plan");

		// The labels an action would move light up.
		m.setHover({HitKind::Slider, 1, -1, 0});
		require(m.lit(1, 0) && m.lit(2, 0) && m.lit(3, 0) && m.lit(0, 17) && !m.lit(4, 0) && !m.lit(1, 1),
			"a picked slider lights every picked one");
		m.setHover({HitKind::Slider, 2, -1, 1});
		require(m.lit(2, 1) && !m.lit(1, 0), "another lights itself");
		m.setHover({HitKind::Lane, 1, 3, 0});
		require(m.lit(2, 0) && !m.lit(3, 0), "lane lights its trigs' tracks");
		m.setHover({});

		// A slider that stops showing is dropped; cmd drops one, a plain click picks one alone.
		m.toggleTrack(3, false);
		require(!m.isSliderPicked(3, 0) && m.sliderPlan(1, 0).size() == 3, "a closed track's slider is dropped");
		m.clickSlider(0, 17, true);
		require(m.pickedSliders() == std::vector<SequencerModel::SliderPick>{{1, 0}, {2, 0}}, "cmd drops one");
		m.clickSlider(2, 0, false);
		require(m.pickedSliders() == std::vector<SequencerModel::SliderPick>{{2, 0}}, "a click picks one alone");
		m.clearSelection();
		require(m.picked().empty() && m.isSliderPicked(2, 0), "clearing the trigs keeps the sliders");
		m.clearSliders();
		require(m.pickedSliders().empty(), "and then the sliders");

		// Locks go on trigs only, and clamp; unlocks need a lock.
		require(!m.lockEdit(0, 1, 17, 50), "no lock without a trig");
		const auto lock = m.lockEdit(0, 4, 17, 200);
		require(lock && lock->kind == md::RamEdit::Kind::Lock && lock->value == 127 && lock->pattern == 18
			&& lock->param == 17, "lock edit");
		require(!m.unlockEdit(0, 4, 17) && m.unlockEdit(0, 16, 17), "unlock needs a lock");
	}

	void testUndo()
	{
		using Kind = md::RamEdit::Kind;
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		m.setView(busyView());
		require(!m.canUndo() && !m.canRedo() && m.undo().edits.empty(), "nothing to undo");
		require(centreHit(m, m.undoButton()).kind == HitKind::UndoButton
			&& centreHit(m, m.redoButton()).kind == HitKind::RedoButton
			&& m.undoButton().x > m.locksX() + 100 && m.redoButton().right() < m.panelButton().x,
			"undo and redo buttons, after the lock count, before the panel's");
		// The kit's button, in two halves, left of them.
		require(centreHit(m, m.saveKitButton()).kind == HitKind::SaveKit
			&& centreHit(m, m.autoSaveButton()).kind == HitKind::AutoSave
			&& m.saveKitButton().x > m.locksX() + 100 && m.autoSaveButton().right() < m.undoButton().x,
			"the kit's button, after the lock count, before undo");

		// A machine put on a track: undo has the old one, its synthesis page and what else the new one moved, once the
		// machine showed it; redo only the new one, which does the same again.
		{
			SequencerModel p(md::MachineModel::Machinedrum, g_width, g_height);
			auto view = busyView();
			for(size_t t = 0; t < 16; ++t)
				for(size_t i = 0; i < 24; ++i)
					view.kit.params[t][i] = static_cast<uint8_t>(t + i);
			view.kit.lfos[2][0] = 7;
			view.kit.effects[8] = 20;
			p.setView(view);
			p.recordMachine(2, p.machineId(2));
			require(!p.canUndo(), "the machine it has is no step");
			p.recordMachine(2, 112);
			auto on = view;
			on.kit.machines[2] = 112;
			on.kit.params[2].fill(0);
			for(size_t i = 8; i < 24; ++i)
				on.kit.params[2][i] = view.kit.params[2][i];
			on.kit.params[5][0] = 90;
			on.kit.lfos[2][0] = 2;
			on.kit.effects[8] = 37;
			p.setView(on);
			// Changed since by other means: undoing the machine leaves it.
			on.kit.params[9][9] = 111;
			p.setView(on);
			const auto undone = p.undo();
			require(undone.edits.empty() && undone.kits.empty() && undone.machine && undone.machine->track == 2
				&& undone.machine->machine == view.kit.machines[2] && undone.machine->sets.size() == 11, "undo a machine");
			const auto has = [&](const int _track, const int _param, const int _value)
			{
				return std::any_of(undone.machine->sets.begin(), undone.machine->sets.end(), [&](const SequencerModel::KitSet& _s)
				{
					return _s.track == _track && _s.param == _param && _s.value == _value;
				});
			};
			require(has(2, 0, 2) && has(2, 7, 9) && has(5, 0, 5) && has(2, SequencerModel::g_lfoSetting, 7) && has(-1, 8, 20),
				"what the machine moved goes back");
			// The old machine moved track 8 as it came back: that is put right, the change from elsewhere left.
			auto back = view;
			back.kit.params[9][9] = 111;
			back.kit.params[7][0] = 55;
			p.setView(back);
			const auto repairs = p.kitRepairs(*undone.machine);
			require(repairs.size() == 1 && repairs[0].track == 7 && repairs[0].param == 0 && repairs[0].value == 7, "one repair");
			require(p.canRedo(), "a machine to put on again");
			const auto redone = p.redo();
			require(redone.machine && redone.machine->machine == 112 && redone.machine->sets.empty()
				&& p.kitRepairs(*redone.machine).empty(), "redo a machine");
		}

		// A trig taken away comes back with its lock.
		m.recordEdit(m.trigEdit(0, 16, false));
		m.endChange();
		require(m.canUndo() && !m.canRedo(), "one step");
		const auto back = m.undo();
		require(back.edits.size() == 2 && back.edits[0].kind == Kind::Trig && back.edits[0].on && back.edits[0].step == 16
			&& back.edits[1].kind == Kind::Lock && back.edits[1].param == 17 && back.edits[1].value == 0
			&& back.edits[1].pattern == 18 && back.kits.empty(), "undo puts the trig back, and its lock");
		require(!m.canUndo() && m.canRedo(), "then it can be redone");
		const auto again = m.redo();
		require(again.edits.size() == 1 && again.edits[0].kind == Kind::Trig && !again.edits[0].on,
			"redo takes it away again");
		(void)m.undo();
		require(m.canRedo(), "undone once more");

		// A drag's edits are one step, from the first value to the last; the kit's too. A new step drops the redo.
		m.recordEdit(*m.lockEdit(0, 8, 17, 40));
		m.recordEdit(*m.lockEdit(0, 8, 17, 50));
		m.recordEdit(*m.lockEdit(0, 0, 17, 60));
		m.recordKit(0, 17, 110);
		m.recordKit(0, 17, 120);
		m.endChange();
		require(m.canUndo() && !m.canRedo(), "a new step drops what could be redone");
		const auto drag = m.undo();
		require(drag.edits.size() == 2 && drag.edits[0].kind == Kind::Lock && drag.edits[0].step == 8
			&& drag.edits[0].value == 30 && drag.edits[1].kind == Kind::Unlock && drag.edits[1].step == 0
			&& drag.edits[1].param == 17, "undo puts each lock back as it was before the drag");
		require(drag.kits.size() == 1 && drag.kits[0].track == 0 && drag.kits[0].param == 17 && drag.kits[0].value == 100,
			"and the kit's value");
		const auto redrag = m.redo();
		require(redrag.edits.size() == 2 && redrag.edits[0].value == 50 && redrag.edits[1].kind == Kind::Lock
			&& redrag.edits[1].value == 60 && redrag.kits.size() == 1 && redrag.kits[0].value == 120,
			"redo, as the drag left them");

		// What ends as it began is no step; with another pattern shown, undo waits for this one.
		m.recordEdit(*m.lockEdit(1, 3, 0, 70));
		m.recordEdit(*m.lockEdit(1, 3, 0, 90));
		m.endChange();
		auto other = busyView();
		other.pattern = 19;
		m.setView(other);
		require(!m.canUndo() && m.undo().edits.empty(), "another pattern shown: nothing to undo");
		m.setView(busyView());
		require(m.undo().edits.size() == 2, "the drag is still the last step");

		// On the MM a moved note goes back to its note.
		SequencerModel mm(md::MachineModel::Monomachine, g_width, g_height);
		auto view = makeView(0, 16);
		mmTrig(view, 1, 2, 0x24);
		mm.setView(view);
		mm.recordEdit(mm.noteEdit(1, 2, 0x25));
		mm.recordEdit(mm.noteEdit(1, 2, 0x26));
		mm.endChange();
		const auto note = mm.undo();
		require(note.edits.size() == 1 && note.edits[0].kind == Kind::Note && note.edits[0].value == 0x24,
			"a note goes back, the note alone");
		mm.recordEdit(mm.noteEdit(1, 7, 0x30));
		mm.endChange();
		const auto added = mm.undo();
		require(added.edits.size() == 1 && !added.edits[0].on && added.edits[0].step == 7, "a note added goes away");
	}

	void testClipboard()
	{
		using Kind = md::RamEdit::Kind;
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		m.setView(busyView());

		// Two trigs copied, one locked; pasted at an empty cell on another track, with the lock.
		m.clickCell(0, 4, false, false);
		m.clickCell(0, 8, true, false);
		require(m.copySelection() && m.hasClipboard(), "copy");
		m.clickCell(2, 20, false, false);
		require(m.cursor() && m.cursor()->track == 2 && m.cursor()->step == 20 && m.picked().empty(),
			"a click on an empty cell puts the cursor there");
		const auto pasted = m.pasteEdits();
		require(pasted && pasted->size() == 3 && (*pasted)[0].kind == Kind::Trig && (*pasted)[0].on
			&& (*pasted)[0].track == 2 && (*pasted)[0].step == 20 && (*pasted)[1].kind == Kind::Trig && (*pasted)[1].step == 24
			&& (*pasted)[2].kind == Kind::Lock && (*pasted)[2].step == 24 && (*pasted)[2].param == 17
			&& (*pasted)[2].value == 30, "paste: two trigs and the lock");
		require(m.cursor()->step == 28, "the cursor moves on past what was pasted, a whole beat at a time");
		auto view = busyView();
		view.trigs[2] |= 1ull << 20 | 1ull << 24;
		m.setView(view);
		require(m.picked() == std::vector<Trig>{{2, 20}, {2, 24}}, "what was pasted is picked once it lands");

		// Another pattern shown, with nothing clicked in it: a paste goes to the tracks and steps it was copied from,
		// or to the first step where the pattern is too short for that.
		{
			SequencerModel p(md::MachineModel::Machinedrum, g_width, g_height);
			p.setView(busyView());
			require(!p.pasteAt(), "nothing to paste, nowhere to paste it");
			p.clickCell(0, 4, false, false);
			p.clickCell(0, 8, true, false);
			p.copySelection();
			auto next = busyView();
			++next.pattern;
			next.trigs = {};
			next.rowCount = 0;
			p.setView(next);
			require(!p.cursor() && p.pasteAt() == Trig{0, 4}, "another pattern: the paste goes where the copy was");
			const auto edits = p.pasteEdits();
			require(edits && edits->size() == 3 && (*edits)[0].pattern == next.pattern && (*edits)[0].track == 0
				&& (*edits)[0].step == 4 && (*edits)[1].step == 8, "paste in another pattern without a click");
			require(p.cursor() && p.cursor()->step == 12, "and the cursor is past it");
			++next.pattern;
			next.length = 4;
			p.setView(next);
			require(p.pasteAt() == Trig{0, 0}, "a pattern shorter than where the copy was: its first step");
		}

		// A lock on a knob the loaded kit's machine lacks (the pattern shown may have another kit) goes along when its
		// trig is moved or pasted on its own track; on another track it stays behind.
		{
			auto odd = busyView();
			addRow(odd, 4, 6);
			odd.rows[3].values[4] = 77;
			const auto locksAt = [](const std::optional<std::vector<md::RamEdit>>& _edits, const int _track)
			{
				std::vector<int> params;
				for(const auto& e : *_edits)
					if(e.kind == Kind::Lock && e.track == _track)
						params.push_back(e.param);
				return params;
			};
			SequencerModel p(md::MachineModel::Machinedrum, g_width, g_height);
			p.setView(odd);
			require(p.label(4, 6).empty(), "TRX-CH has no seventh knob");
			p.clickCell(4, 4, false, false);
			require(locksAt(p.moveEdits(0, 1, false), 4) == std::vector<int>{2, 6}, "a move along the track keeps every lock");
			p.clickCell(4, 4, false, false);
			require(p.copySelection(), "copy the odd lock");
			p.clickCell(4, 12, false, false);
			require(locksAt(p.pasteEdits(), 4) == std::vector<int>{2, 6}, "so does a paste on the track");
			p.clickCell(5, 12, false, false);
			const auto across = locksAt(p.pasteEdits(), 5);
			require(std::find(across.begin(), across.end(), 6) == across.end() || !p.label(5, 6).empty(),
				"on another track a lock without a knob stays behind");
		}

		// Moving: the selection lands two steps on with its lock, the original taken away; kept inside the pattern.
		m.clickCell(0, 8, false, false);
		int tracks = 0, steps = 100;
		m.clampMove(tracks, steps);
		require(tracks == 0 && steps == 23, "a move stays inside the pattern");
		const auto moved = m.moveEdits(0, 2, false);
		require(moved && moved->size() == 3 && (*moved)[0].kind == Kind::Trig && !(*moved)[0].on && (*moved)[0].step == 8
			&& (*moved)[1].kind == Kind::Trig && (*moved)[1].on && (*moved)[1].step == 10
			&& (*moved)[2].kind == Kind::Lock && (*moved)[2].step == 10 && (*moved)[2].value == 30, "move");
		require(m.picked().empty() && m.cursor()->step == 10, "the cursor follows the move");
		// With alt, a copy: the original stays.
		m.clickCell(0, 4, false, false);
		const auto copied = m.moveEdits(1, 0, true);
		require(copied && copied->size() == 1 && (*copied)[0].track == 1 && (*copied)[0].step == 4 && (*copied)[0].on,
			"alt copies");
		// A trig moved onto another takes its place, locks and all.
		m.clickCell(0, 0, false, false);
		const auto over = m.moveEdits(0, 16, false);
		require(over && over->size() == 2 && !(*over)[0].on && (*over)[0].step == 0 && (*over)[1].kind == Kind::Unlock
			&& (*over)[1].step == 16 && (*over)[1].param == 17, "a move replaces what it lands on");

		// Delete takes the selection away.
		m.clickCell(0, 4, false, false);
		m.clickCell(0, 8, true, false);
		const auto gone = m.deleteEdits();
		require(gone.size() == 2 && !gone[0].on && !gone[1].on && m.picked().empty(), "delete");

		// With every lock row used, a paste that needs a new one is refused whole.
		auto full = busyView();
		for(uint8_t t = 6; t < 16 && full.rowCount < 64; ++t)
			for(uint8_t p = 0; p < 8 && full.rowCount < 64; ++p)
				addRow(full, t, p);
		m.setView(full);
		m.clickCell(0, 8, false, false);
		m.copySelection();
		m.clickCell(2, 20, false, false);
		require(!m.pasteEdits() && m.cursor()->step == 20, "no lock row left: the paste is refused");
		m.clickCell(0, 0, false, false);
		require(m.moveEdits(0, 1, false).has_value(), "a move needing no new row goes ahead");
	}

	void testMarksTravel()
	{
		using Kind = md::RamEdit::Kind;
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		auto view = busyView();
		view.flags[static_cast<size_t>(md::RamFlag::Accent)][0] |= 1ull << 4;
		m.setView(view);
		require(m.mark(0, 4, Mark::Accent) && !m.mark(0, 8, Mark::Accent), "the track's own accent");

		// A pasted trig takes its accent along; a moved one leaves none behind.
		m.clickCell(0, 4, false, false);
		m.copySelection();
		m.clickCell(2, 20, false, false);
		const auto pasted = m.pasteEdits();
		const auto has = [](const std::vector<md::RamEdit>& _edits, const int _track, const int _step, const bool _on)
		{
			return std::any_of(_edits.begin(), _edits.end(), [&](const md::RamEdit& _e)
			{
				return _e.kind == Kind::Flag && _e.track == _track && _e.step == _step && _e.on == _on
					&& _e.param == static_cast<uint8_t>(md::RamFlag::Accent);
			});
		};
		require(pasted && has(*pasted, 2, 20, true), "the paste carries the accent");
		m.clickCell(0, 4, false, false);
		const auto moved = m.moveEdits(0, 1, false);
		require(moved && has(*moved, 0, 5, true) && has(*moved, 0, 4, false), "the move carries the accent");

		// Undo of a mark set by hand takes it away again.
		m.recordEdit(m.markEdit(1, 9, Mark::Accent, true));
		m.endChange();
		const auto undo = m.undo();
		require(has(undo.edits, 1, 9, false), "undo takes the mark away");
	}

	void testTopBarAndMachines()
	{
		using Kind = md::RamEdit::Kind;
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		auto view = busyView();
		view.swing = 58;
		view.accentAmount = 127;
		view.tempo = 120 * 24;
		view.tempoMultiplier = 1;
		m.setView(view);
		require(centreHit(m, m.speedBox()).kind == HitKind::Speed && centreHit(m, m.swingBox()).kind == HitKind::Swing
			&& centreHit(m, m.accentBox()).kind == HitKind::Accent && centreHit(m, m.tempoBox()).kind == HitKind::Tempo,
			"the top bar's boxes");
		require(m.playButton().right() < m.tempoBox().x && m.tempoBox().right() < m.launchButton().x
			&& m.patternButton().right() < m.lengthBox().x && m.lengthBox().right() < m.speedBox().x
			&& m.speedBox().right() < m.swingBox().x && m.swingBox().right() < m.accentBox().x
			&& m.accentBox().right() < m.locksX() && m.locksX() + 100 < m.saveKitButton().x - 68
			&& m.saveKitButton().right() < m.autoSaveButton().x && m.autoSaveButton().right() < m.undoButton().x
			&& m.undoButton().right() < m.redoButton().x && m.redoButton().right() < m.panelButton().x,
			"the bar's controls keep apart");
		require(m.speed() == 1 && std::string(SequencerModel::speedName(m.speed())) == "2x" && m.swing() == 58
			&& m.accent() == 15 && m.tempo() == 2880, "the pattern's values");
		const auto speed = m.speedEdit(5);
		require(speed.kind == Kind::TempoMultiplier && speed.value == 3, "speed kept to the MD's four");
		require(m.swingEdit(90).value == 80 && m.swingEdit(10).value == 50 && m.swingEdit(66).kind == Kind::Swing,
			"swing kept to 50-80");
		require(m.accentEdit(15).value == 127 && m.accentEdit(8).value == md::RamBridge::mdAccentValue(8)
			&& m.accentEdit(8).kind == Kind::AccentAmount, "accent as the panel sets it");

		// The speeds: a menu under the speed's button.
		m.openSpeeds();
		require(m.speedsOpen() && m.speedsRect().x == m.speedBox().x && m.speedsRect().y > m.speedBox().bottom(),
			"the speeds open under their button");
		for(int k = 0; k < m.speeds(); ++k)
		{
			const auto cell = centreHit(m, m.speedCell(k));
			require(cell.kind == HitKind::SpeedCell && cell.param == k, "a speed's cell");
		}
		require(m.hitTest(m.width() - 5, m.height() - 5).kind == HitKind::MenuOutside, "outside the speeds");
		m.closeSpeeds();

		// The machines: from a track's name, a button, every family, the track's own among them.
		const auto name = m.machineButton(2);
		require(centreHit(m, name).kind == HitKind::Machine && centreHit(m, name).track == 2
			&& name.x > 20 && name.right() < SequencerModel::g_gutter, "the machine button");
		require(m.hitTest(10, m.rowTop(2) + 5).kind == HitKind::Fold, "the fold by the number");
		m.openSpeeds();
		m.openMachines(2);
		require(m.machinesTrack() == 2 && !m.speedsOpen(), "the machines open, the speeds close");
		const auto cells = m.machineCells();
		const auto own = std::find_if(cells.begin(), cells.end(), [&](const SequencerModel::MachineCell& _c)
		{
			return _c.id == m.machineId(2);
		});
		require(cells.size() > 100 && own != cells.end() && own->family + '-' + own->name == m.trackName(2),
			"every machine, the track's own by its name");
		require(m.machinesRect().right() <= g_width && m.machinesRect().bottom() <= g_height, "the machines fit");
		const auto box = m.machinesRect();
		const auto overlap = [](const SequencerModel::Rect& _a, const SequencerModel::Rect& _b)
		{
			return _a.x < _b.right() && _b.x < _a.right() && _a.y < _b.bottom() && _b.y < _a.bottom();
		};
		for(size_t i = 0; i < cells.size(); ++i)
		{
			require(box.contains(cells[i].rect.x, cells[i].rect.y) && box.contains(cells[i].rect.right() - 1,
				cells[i].rect.bottom() - 1) && !cells[i].label.empty(), "each machine in the menu, named");
			for(size_t j = i + 1; j < cells.size(); ++j)
				require(!overlap(cells[i].rect, cells[j].rect) && cells[i].id != cells[j].id, "machines overlap");
		}
		const auto cellOf = [&](const int _id)
		{
			return *std::find_if(cells.begin(), cells.end(), [&](const SequencerModel::MachineCell& _c)
			{
				return _c.id == _id;
			});
		};
		// The drums by instrument: the toms in a row, TRX before E12; a single one takes its slot.
		const auto trxTom = cellOf(18);
		const auto e12Low = cellOf(51);
		const auto efmTom = cellOf(34);
		require(trxTom.label == "Tom" && e12Low.label == "Low" && trxTom.rect.y == e12Low.rect.y
			&& trxTom.rect.x < efmTom.rect.x && efmTom.rect.x < e12Low.rect.x && efmTom.rect.w > 2 * trxTom.rect.w,
			"the toms by family");
		require(cellOf(16).rect.y < trxTom.rect.y && cellOf(83).label == "Follower B", "the rows, the other machines");
		require(std::none_of(cells.begin(), cells.end(), [](const SequencerModel::MachineCell& _c)
		{
			return _c.id == 29 || _c.id == 4 || _c.id == 8 || _c.id == 86;
		}), "no machine 1.63 lacks");
		const auto headings = m.machineHeadings();
		require(std::count_if(headings.begin(), headings.end(), [](const SequencerModel::MachineHeading& _h)
		{
			return _h.column;
		}) == 4 && std::any_of(headings.begin(), headings.end(), [](const SequencerModel::MachineHeading& _h)
		{
			return _h.text == "Percussion";
		}), "the headings");
		const auto hit = centreHit(m, cells[3].rect);
		require(hit.kind == HitKind::MachineCell && hit.param == cells[3].id && hit.track == 2, "a machine's cell");
		require(m.hitTest(2, 2).kind == HitKind::MenuOutside, "outside the machines");
		m.openPatterns();
		require(m.machinesTrack() < 0, "the patterns close the machines");

		SequencerModel mm(md::MachineModel::Monomachine, g_width, g_height);
		mm.setView(busyView());
		require(mm.accentBox().w == 0 && mm.speeds() == 2 && mm.speedEdit(3).value == 1, "the MM: no accent, two speeds");
		require(mm.swingBox().right() < mm.locksX(), "MM boxes keep apart");
		mm.openMachines(0);
		const auto mmCells = mm.machineCells();
		require(mmCells.size() == 22 && mm.machinesRect().right() <= g_width
			&& std::any_of(mmCells.begin(), mmCells.end(), [](const SequencerModel::MachineCell& _c)
		{
			return _c.id == 32 && _c.label == "Double draw" && _c.family == "DPRO" && _c.name == "DDRW";
		}), "the MM's machines by their names");
	}

	void testPages()
	{
		for(const auto machine : {md::MachineModel::Machinedrum, md::MachineModel::Monomachine})
		{
			SequencerModel m(machine, g_width, g_height);
			m.setView(busyView());
			const auto count = static_cast<int>(m.groups().size());

			// A tab per page over the sliders' column, no wider than a page.
			for(int g = 0; g < count; ++g)
			{
				const auto r = m.pageTab(g);
				const auto hit = centreHit(m, r);
				require(hit.kind == HitKind::PageTab && hit.group == g && r.x > m.timelineWidth() && r.y > SequencerModel::g_topBar
					&& r.bottom() < m.rowsTop() && (g == 0 || r.x > m.pageTab(g - 1).right()), "a page's tab");
			}
			require(m.pageTab(count - 1).right() <= m.timelineWidth() + m.columnWidth() - 9.0f, "the tabs fit");
			require(m.pageTab(count).empty(), "no tab past the last");

			// With every track closed a click opens them all, on the page; one on the page shown already, too.
			m.clickPage(0, false);
			require(m.allOpen() && m.shownPages() == std::vector<uint8_t>{0}, "a tab opens every closed track");
			m.toggleTrack(-1, false);
			m.clickPage(0, true);
			require(m.allOpen() && m.showsPage(0), "cmd on the only page keeps it");

			// A click shows a page alone, on every open track; closed ones stay closed.
			m.toggleTrack(1, false);
			m.clickPage(1, false);
			require(m.shownPages() == std::vector<uint8_t>{1} && !m.trackView(1).open && m.pages(1).empty()
				&& m.pages(0).size() == 1 && m.pages(0)[0].group == 1 && m.pages(4)[0].group == 1, "one page on every open track");
			const auto one = m.pagesHeight(0);
			require(m.pages(0)[0].panel.x == m.timelineWidth() + 6, "the page at the column's left");

			// Cmd adds one and drops one, stacked in their order; the last stays.
			m.clickPage(0, true);
			require(m.shownPages() == std::vector<uint8_t>{0, 1} && m.pages(0).size() == 2 && m.pages(0)[0].group == 0
				&& m.pages(0)[1].panel.y == m.pages(0)[0].panel.bottom() + SequencerModel::g_pageGap
				&& m.pagesHeight(0) > one, "two pages, stacked");
			m.toggleTrack(1, false);
			require(m.pages(1).size() == 2, "a track opens on the pages shown");
			m.clickPage(1, true);
			m.clickPage(0, true);
			require(m.shownPages() == std::vector<uint8_t>{0}, "the last page stays");

			// A slider picked on a page is dropped when the page goes.
			m.clickSlider(0, m.pages(0)[0].sliders[0].param, false);
			require(m.pickedSliders().size() == 1, "a page's slider picked");
			m.clickPage(1, false);
			require(m.pickedSliders().empty(), "gone with its page");
		}
	}

	void testColours()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		m.setView(busyView());
		// Each track its own, none like mute's or solo's: the MD's in the palette's order, the MM's spread over it.
		SequencerModel mono(md::MachineModel::Monomachine, g_width, g_height);
		for(const auto* tracks : {&m, &mono})
		{
			std::vector<uint32_t> seen;
			for(int t = 0; t < tracks->tracks(); ++t)
			{
				const auto c = tracks->trackColour(t);
				require(c == tracks->autoColour(t) && tracks->ownColour(t) == 0 && c != 0xd0a23e && c != 0x5d9fd8
					&& std::find(seen.begin(), seen.end(), c) == seen.end(), "a colour per track");
				seen.push_back(c);
			}
		}
		require(m.autoColour(5) == SequencerModel::paletteColour(5) && mono.autoColour(1) == SequencerModel::paletteColour(2)
			&& mono.autoColour(5) == SequencerModel::paletteColour(14), "in order, and spread");
		// The menu, from a right-click on the name: Auto, then the palette.
		m.openColours(3);
		require(m.coloursTrack() == 3 && m.coloursRect().x == m.machineButton(3).x, "the colours open by the name");
		const auto autoHit = centreHit(m, m.colourCell(-1));
		const auto fifth = centreHit(m, m.colourCell(4));
		require(autoHit.kind == HitKind::ColourCell && autoHit.param == -1 && autoHit.track == 3
			&& fifth.kind == HitKind::ColourCell && fifth.param == 4, "the swatches");
		require(m.hitTest(m.width() - 5, m.height() - 5).kind == HitKind::MenuOutside, "outside the colours");
		m.setTrackColour(3, SequencerModel::paletteColour(4));
		require(m.trackColour(3) == SequencerModel::paletteColour(4) && m.ownColour(3) != 0, "a colour chosen");
		// Kept with what the tracks show; Auto goes back to the track's own.
		SequencerModel other(md::MachineModel::Machinedrum, g_width, g_height);
		other.setView(busyView());
		other.loadTracks(m.saveTracks());
		require(other.trackColour(3) == SequencerModel::paletteColour(4) && other.ownColour(2) == 0, "saved and loaded");
		m.setTrackColour(3, 0);
		require(m.trackColour(3) == m.autoColour(3), "auto again");
		m.openSpeeds();
		require(m.coloursTrack() < 0, "another menu closes the colours");
	}

	void testMonomachine()
	{
		SequencerModel m(md::MachineModel::Monomachine, g_width, g_height);
		auto view = makeView(0, 16);
		mmTrig(view, 1, 2, 0x24);
		mmTrig(view, 1, 10, 0x2b);
		view.kit.machines[0] = 4;	// SWAVE-SAW: no knob D
		m.setView(view);

		require(m.tracks() == 6, "six tracks");
		requireCells(m, "on the MM");
		require(m.trackName(0) == "SWAVE-SAW" && m.trackName(1) == "GND-GND", "MM track names");
		require(m.label(0, 3).empty() && !m.label(0, 4).empty(), "SWAVE-SAW has no knob D");
		require(m.label(0, 13) == "Amp volume" && m.label(0, 39) == "LFO 1 depth" && m.label(0, 56).empty(), "MM names");

		// A new trig takes the note of the track's trig before it, wrapping round the pattern.
		require(m.trigEdit(1, 12, true).note == 0x2b, "note from the trig before");
		require(m.trigEdit(1, 5, true).note == 0x24, "note from the trig before, earlier");
		require(m.trigEdit(1, 0, true).note == 0x2b, "note wraps round the pattern");
		require(m.trigEdit(4, 3, true).note == 0x30, "default note on an empty track");

		// An open track shows its notes in a piano roll, from two below its lowest to two above its highest, and at
		// least g_noteSpan of them; its lanes go under it.
		require(m.notesHeight(1) == 0 && m.note(1, 2) == 0x24 && m.note(1, 3) == -1, "notes, closed");
		require(SequencerModel::noteName(60) == "C3" && SequencerModel::noteName(0x25) == "C#1", "note names as Live's");
		m.toggleTrack(1, false);
		require(m.noteLow(1) == 33 && m.noteHigh(1) == 45 && m.notesHeight(1) == 13 * SequencerModel::g_semitone,
			"the notes lane's range");
		require(m.laneTop(1, 0) == m.notesTop(1) + m.notesHeight(1) && m.notesTop(1) == m.rowTop(1) + m.rowHeight() + m.marksHeight(1),
			"lanes under the notes");
		require(m.trackBottom(1) - m.rowTop(1) >= m.rowHeight() + m.notesHeight(1), "the track holds its notes");
		requireCells(m, "with a notes lane");
		const auto nr = m.noteRect(1, 10);
		require(!nr.empty() && nr.y >= m.noteY(1, 0x2b) && nr.bottom() <= m.noteY(1, 0x2b) + SequencerModel::g_semitone,
			"a note in its row");
		const auto nh = centreHit(m, nr);
		require(nh.kind == HitKind::Note && nh.track == 1 && nh.step == 10 && nh.param == 0x2b, "note hit");
		const auto off = m.hitTest(m.stepX(4) + 2, m.noteY(1, 40) + 2);
		require(off.kind == HitKind::Note && off.step == 4 && off.param == 40, "a hit off the notes");
		require(m.noteEdit(1, 10, 0x30).kind == md::RamEdit::Kind::Note && m.noteEdit(1, 10, 0x30).value == 0x30
			&& m.noteEdit(1, 4, 200).kind == md::RamEdit::Kind::Trig && m.noteEdit(1, 4, 200).on
			&& m.noteEdit(1, 4, 200).note == 127, "note edits: a trig's note alone, or a new trig with it");
		m.sweep({m.stepX(1), m.noteY(1, 0x24) + 1, m.stepX(12), m.noteY(1, 0x24) + 3}, {});
		require(m.picked() == std::vector<SequencerModel::Trig>{{1, 2}}, "a sweep in the notes lane takes its notes");
		m.endSweep();
		m.clearSelection();
		m.toggleTrack(1, false);
		require(m.notesHeight(1) == 0, "closed again");

		// The menu has a column per group, four to a row, and fits the board.
		m.openMenu(0, m.rowTop(0) + m.rowHeight(), true);
		const auto r = m.menuRect();
		require(m.menuColumns().size() == 7 && r.x >= 0 && r.bottom() <= m.height(), "MM menu");
		require(m.valueText(14, 0) == "\xe2\x88\x92" "64", "amp pan is bipolar");
	}

	// The MM trig's parts: which of amp, filter and LFO it starts, each a row of the marks, before slide and swing.
	void testMmParts()
	{
		using Kind = md::RamEdit::Kind;
		SequencerModel m(md::MachineModel::Monomachine, g_width, g_height);
		auto view = makeView(0, 16);
		mmTrig(view, 1, 2, 0x24);	// a full trig
		mmBit(view, md::RamMmTrig::Filter, 1, 5);	// filter alone, as trig select places it
		mmBit(view, md::RamMmTrig::Note, 1, 7);	// trigless: the note trig alone, no note
		mmTrig(view, 1, 9, 0x30);	// a full trig with its amp taken away
		view.trigs[1] &= ~(1ull << 9);
		addRow(view, 1, 20);
		view.rows[0].values[9] = 50;
		view.rowCount = 1;
		m.setView(view);

		require(m.markRows() == 5 && m.markFlag(0) == Mark::Amp && m.markFlag(1) == Mark::Filter
			&& m.markFlag(2) == Mark::Lfo && m.markFlag(3) == Mark::Slide && m.markFlag(4) == Mark::Swing,
			"the MM's mark rows: amp, filter, LFO, slide, swing");
		require(m.trig(1, 2) && m.trig(1, 5) && m.trig(1, 7) && m.trig(1, 9) && !m.trig(1, 3),
			"a trig is any of its parts, or its note trig alone");
		require(!m.partial(1, 2) && m.partial(1, 5) && m.partial(1, 7) && m.partial(1, 9), "partial trigs");
		require(m.mark(1, 5, Mark::Filter) && !m.mark(1, 5, Mark::Amp) && m.mark(1, 9, Mark::Lfo)
			&& !m.mark(1, 9, Mark::Amp) && !m.mark(1, 2, Mark::Accent), "the parts as marks");
		m.toggleTrack(1, false);
		m.openMenu(1, m.rowTop(1), true);
		m.chooseMarks();
		m.closeMenu();
		require(m.marksHeight(1) == 5 * SequencerModel::g_markRow, "five rows");
		require(centreHit(m, m.markCell(1, 1, 5)) == SequencerModel::Hit{HitKind::Mark, 1, 5, static_cast<int>(Mark::Filter)},
			"filter's row");
		require(m.markAllRect(1, 0).w == 0, "no switch to the pattern's steps on the MM");

		const auto is = [](const md::RamEdit& _e, const Kind _kind, const int _step, const bool _on, const int _param = -1)
		{
			return _e.kind == _kind && _e.track == 1 && _e.step == _step && _e.on == _on
				&& (_param < 0 || _e.param == _param);
		};
		constexpr int amp = static_cast<int>(md::RamMmTrig::Amp);
		constexpr int filter = static_cast<int>(md::RamMmTrig::Filter);
		constexpr int lfo = static_cast<int>(md::RamMmTrig::Lfo);
		require(is(m.markEdit(1, 3, Mark::Amp, true), Kind::MmTrig, 3, true, amp), "a part placed alone");
		require(is(m.markEdit(1, 9, Mark::Filter, false), Kind::MmTrig, 9, false, filter),
			"a part taken away; the note trig keeps the trig");
		require(is(m.markEdit(1, 5, Mark::Filter, false), Kind::Trig, 5, false),
			"the last part of a trig without a note trig takes the trig, and its locks");
		require(m.noteEdit(1, 9, 0x31).kind == Kind::Note, "a note changed alone keeps the parts");
		require(m.noteEdit(1, 7, 0x2a).kind == Kind::Note && m.noteEdit(1, 7, 0x2a).value == 0x2a
			&& m.noteEdit(1, 5, 0x2a).kind == Kind::Note, "a trigless trig, and filter alone, take a note and stay as they are");

		// Undo puts the parts back as they were.
		m.recordEdit(m.markEdit(1, 2, Mark::Amp, false));
		m.endChange();
		auto undo = m.undo().edits;
		require(undo.size() == 1 && is(undo[0], Kind::MmTrig, 2, true, amp), "undo of a part");
		m.recordEdit(m.trigEdit(1, 9, false));
		m.endChange();
		undo = m.undo().edits;
		require(undo.size() == 3 && is(undo[0], Kind::Trig, 9, true) && undo[0].note == 0x30
			&& is(undo[1], Kind::MmTrig, 9, false, amp) && undo[2].kind == Kind::Lock && undo[2].value == 50,
			"undo of a trig without its amp: the trig, its amp taken away, its lock");
		m.recordEdit(m.trigEdit(1, 5, false));
		m.endChange();
		undo = m.undo().edits;
		require(undo.size() == 1 && is(undo[0], Kind::MmTrig, 5, true, filter), "undo of filter alone");
		m.recordEdit(m.trigEdit(1, 7, false));
		m.endChange();
		undo = m.undo().edits;
		require(undo.size() == 4 && is(undo[0], Kind::Trig, 7, true) && undo[0].note == 0xff
			&& is(undo[1], Kind::MmTrig, 7, false, amp) && is(undo[2], Kind::MmTrig, 7, false, filter)
			&& is(undo[3], Kind::MmTrig, 7, false, lfo), "undo of a trigless trig: the note trig alone, no note");
		m.recordEdit(m.markEdit(1, 3, Mark::Lfo, true));
		m.endChange();
		undo = m.undo().edits;
		require(undo.size() == 1 && is(undo[0], Kind::Trig, 3, false), "undo of a part placed alone");

		// A note given to a trigless trig: undo takes it away again with the trig, put back without a note; redo
		// gives it the note alone.
		m.recordEdit(m.noteEdit(1, 7, 0x2a));
		m.endChange();
		undo = m.undo().edits;
		require(undo.size() == 4 && is(undo[0], Kind::Trig, 7, true) && undo[0].note == 0xff
			&& is(undo[3], Kind::MmTrig, 7, false, lfo), "undo of a trigless trig's note");
		auto redo = m.redo().edits;
		require(redo.size() == 1 && redo[0].kind == Kind::Note && redo[0].step == 7 && redo[0].value == 0x2a,
			"redo of a trigless trig's note");
		// And to filter alone: the trig goes, and filter comes back without the note.
		m.recordEdit(m.noteEdit(1, 5, 0x2b));
		m.endChange();
		undo = m.undo().edits;
		require(undo.size() == 2 && is(undo[0], Kind::Trig, 5, false) && is(undo[1], Kind::MmTrig, 5, true, filter),
			"undo of filter alone's note");
		redo = m.redo().edits;
		require(redo.size() == 1 && redo[0].kind == Kind::Note && redo[0].value == 0x2b, "redo of filter alone's note");

		// A paste keeps the parts.
		m.clickCell(1, 5, false, false);
		require(m.copySelection(), "copy filter alone");
		m.clickCell(1, 12, false, false);
		const auto pasted = m.pasteEdits();
		require(pasted && pasted->size() == 1 && is((*pasted)[0], Kind::MmTrig, 12, true, filter), "paste filter alone");
	}
}

namespace
{
	void testMutes()
	{
		SequencerModel m(md::MachineModel::Machinedrum, g_width, g_height);
		auto view = busyView();
		view.mutes = 1 << 3;
		m.setView(view);
		require(m.muted(3) && m.silent(3) && !m.muted(0) && m.wantedMutes() == 1 << 3 && !m.mutesPending(),
			"the machine's mutes are taken");

		// The buttons sit at the row's end, after the sliders.
		const auto mh = centreHit(m, m.muteRect(2));
		require(mh.kind == HitKind::Mute && mh.track == 2 && centreHit(m, m.soloRect(2)).kind == HitKind::Solo,
			"mute and solo hits");
		require(m.muteRect(2).x >= m.sliderX() && m.soloRect(2).right() < m.choiceX() - 5
			&& m.choiceX() + 6 <= m.timelineWidth(), "at the row's end, then the sliders icon");
		require(m.hitTest(m.choiceX(), m.rowTop(2) + m.rowHeight() / 2).kind == HitKind::Choice, "the sliders still");

		m.clickMute(2);
		require(m.muted(2) && m.wantedMutes() == (1 << 3 | 1 << 2) && m.mutesPending(), "mute");
		view.mutes = 1 << 3 | 1 << 2;
		m.setView(view);
		require(m.mutesPending(), "the view alone does not say all has arrived");
		m.settleMutes();
		require(!m.mutesPending() && m.muted(2) && m.muted(3), "the machine took it");

		// Exclusive solo; a second one added.
		m.clickSolo(5, false);
		require(m.soloed(5) && m.wantedMutes() == (0xffff & ~(1 << 5)) && m.muted(2) && !m.muted(7),
			"a solo mutes the rest on the machine, and keeps the mutes set here");
		m.clickSolo(6, true);
		require(m.wantedMutes() == (0xffff & ~(1 << 5 | 1 << 6)), "a second solo");
		view.mutes = m.wantedMutes();
		m.setView(view);
		m.settleMutes();
		require(!m.mutesPending() && m.muted(2) && !m.muted(7) && m.silent(7), "solo taken");

		// Saved with the board's view, and brought back.
		const auto saved = m.saveTracks();
		require(saved.find("s 96 12\n") != std::string::npos, "solos saved with the mutes: " + saved);
		SequencerModel n(md::MachineModel::Machinedrum, g_width, g_height);
		n.setView(view);
		n.loadTracks(saved);
		n.settleMutes();
		require(n.soloed(5) && n.soloed(6) && n.muted(2) && n.muted(3) && !n.muted(7) && !n.mutesPending(),
			"solos restored");

		// Ending the solos puts the mutes back.
		m.clickSolo(5, true);
		m.clickSolo(6, true);
		require(m.wantedMutes() == (1 << 3 | 1 << 2) && m.mutesPending() && m.saveTracks().find("s ") == std::string::npos,
			"solo off");
		view.mutes = m.wantedMutes();
		m.setView(view);
		m.settleMutes();
		require(!m.mutesPending() && m.muted(2) && !m.soloed(5), "solo off taken");

		// A solo on and off again before the machine shows either: its mutes on the way are not taken for its own.
		const auto before = m.wantedMutes();
		m.clickSolo(7, false);
		const auto solo = m.wantedMutes();
		m.clickSolo(7, false);
		require(m.mutesPending() && m.wantedMutes() == before, "off again, as the machine still has it");
		view.mutes = solo;
		m.setView(view);
		require(m.wantedMutes() == before && !m.soloed(7) && !m.muted(9), "the solo arriving late changes nothing");
		view.mutes = before;
		m.setView(view);
		m.settleMutes();
		require(m.wantedMutes() == before && !m.mutesPending(), "nothing stuck");

		// Mutes changed on the machine's panel are taken, and end a solo.
		m.clickSolo(0, false);
		view.mutes = m.wantedMutes();
		m.setView(view);
		m.settleMutes();
		view.mutes = 1;
		m.setView(view);
		require(!m.soloed(0) && m.muted(0) && !m.muted(2) && m.wantedMutes() == 1, "the panel's mutes taken");

		// What the machine does not take, it keeps.
		m.clickMute(9);
		require(m.mutesPending(), "pending");
		m.settleMutes();
		require(!m.muted(9) && !m.mutesPending(), "settled to the machine's");
	}

	// Patterns: the top bar's launch triangle, pattern button, length and the way back to the machine's pattern, each
	// in the pattern area between the play button and the song and pattern tabs; the popup of all 128; which pattern
	// the board shows and when it follows the machine's; cues; and the length edit.
	void testPatterns(const md::MachineModel _model)
	{
		SequencerModel m(_model, g_width, g_height);
		const auto overlap = [](const SequencerModel::Rect& _a, const SequencerModel::Rect& _b)
		{
			return _a.x < _b.right() && _b.x < _a.right() && _a.y < _b.bottom() && _b.y < _a.bottom();
		};

		// Nothing known yet: the board waits for the machine's pattern.
		require(m.shownPattern() == -1 && m.following() && m.watchedPattern() == md::RamBridge::g_watchPlaying,
			"unknown pattern");
		require(centreHit(m, m.launchButton()).kind == HitKind::None, "no launch without a pattern");
		require(centreHit(m, m.patternButton()).kind == HitKind::Patterns, "the pattern button without a view");
		require(centreHit(m, m.lengthBox()).kind == HitKind::None, "no length without a view");

		m.setMachinePattern(18);
		auto view = busyView();
		require(m.wants(view) && !m.wants(makeView(5, 16)), "the board takes the machine's pattern only");
		m.setView(view);
		m.setStep(3, true);
		require(m.shownPattern() == 18 && m.following() && m.playStep() == 3 && m.playing(), "following B03");
		require(m.followButton().empty(), "no way back while following");

		const std::vector<SequencerModel::Rect> bar{m.launchButton(), m.patternButton(), m.lengthBox(), m.speedBox(),
			m.swingBox(), m.accentBox()};
		for(size_t i = 0; i < bar.size(); ++i)
		{
			const auto& r = bar[i];
			if(r.w <= 0)
				continue;	// the MM's accent
			require(r.x >= m.tempoBox().right() + 8.0f && r.right() <= m.locksX() && r.y >= 0
				&& r.bottom() <= SequencerModel::g_topBar, "pattern controls stay in the pattern area");
			for(size_t j = i + 1; j < bar.size(); ++j)
				require(!overlap(r, bar[j]), "pattern controls overlap");
		}
		auto hit = centreHit(m, m.launchButton());
		require(hit.kind == HitKind::Launch && hit.pattern == 18, "launch hit");
		require(centreHit(m, m.lengthBox()).kind == HitKind::Length, "length hit");

		// Another pattern shown: the board stops following and watches it, and offers the machine's.
		m.showPattern(5);
		require(m.shownPattern() == 5 && !m.following() && m.watchedPattern() == 5 && !m.wants(view)
			&& m.wants(makeView(5, 16)), "showing A06");
		require(m.playStep() == -1 && m.playing(), "no playhead on a pattern the machine does not play");
		const auto follow = m.followButton();
		require(!follow.empty() && follow.right() < m.saveKitButton().x && follow.x > m.locksX() + 100
			&& !overlap(follow, m.accentBox()), "the way back, by the kit's button");
		hit = centreHit(m, follow);
		require(hit.kind == HitKind::Follow && hit.pattern == 18, "follow hit");
		m.setView(makeView(5, 16));
		require(m.playStep() == -1 && centreHit(m, m.launchButton()).pattern == 5, "launch plays the pattern shown");

		// The machine moves on: the board stays, until the machine comes to the pattern shown.
		m.setMachinePattern(19);
		require(m.shownPattern() == 5 && !m.following(), "the machine moved on");
		m.setMachinePattern(5);
		require(m.shownPattern() == 5 && m.following() && m.playStep() == 3, "the machine came to it: following");
		m.setMachinePattern(6);
		require(m.shownPattern() == 6 && m.watchedPattern() == md::RamBridge::g_watchPlaying, "following on");
		// Choosing the machine's own pattern follows it again.
		m.showPattern(7);
		m.showPattern(6);
		require(m.following(), "the machine's pattern chosen: following");

		// Cues: until the machine takes the pattern or another, and none for its own.
		m.cue(9);
		require(m.cued() == 9, "cued");
		m.setMachinePattern(9);
		require(m.cued() == -1, "the cue reached");
		m.cue(9);
		require(m.cued() == -1, "no cue for the machine's pattern");
		m.cue(10);
		m.setMachinePattern(11);
		require(m.cued() == -1, "another pattern chosen on the machine drops the cue");

		// The popup: sixteen to a bank's row, in fours, under the pattern button and on the board.
		m.openMenu(0, 100.0f, true);
		m.openPatterns();
		require(m.patternsOpen() && !m.menuOpen(), "the patterns close the menu");
		const auto r = m.patternsRect();
		require(r.x >= 0 && r.right() <= m.width() && r.y >= SequencerModel::g_topBar && r.bottom() <= m.height(),
			"the patterns fit the board");
		for(int p = 0; p < SequencerModel::g_patterns; ++p)
		{
			const auto c = m.patternCell(p);
			require(c.x >= r.x && c.right() <= r.right() && c.y >= r.y && c.bottom() <= r.bottom(),
				"cell in the popup");
			if(p % SequencerModel::g_patternColumns != 0)
			{
				const auto left = m.patternCell(p - 1);
				const auto gap = c.x - left.right();
				const auto group = p % 4 == 0;
				require(c.y == left.y && gap == SequencerModel::g_patternGap
					+ (group ? SequencerModel::g_patternGroupGap : 0.0f), "cells in fours");
			}
			if(p >= SequencerModel::g_patternColumns)
				require(c.x == m.patternCell(p - SequencerModel::g_patternColumns).x
					&& c.y > m.patternCell(p - SequencerModel::g_patternColumns).bottom(), "banks in rows");
			hit = m.hitTest(c.x + SequencerModel::g_patternLaunch + 4.0f, c.y + c.h / 2);
			require(hit.kind == HitKind::PatternCell && hit.pattern == p, "cell hit " + SequencerModel::patternName(p));
			hit = m.hitTest(c.x + 3.0f, c.y + c.h / 2);
			require(hit.kind == HitKind::PatternLaunch && hit.pattern == p,
				"launch hit " + SequencerModel::patternName(p));
		}
		require(SequencerModel::patternName(127) == "H16" && m.patternCell(127).right() > m.patternCell(126).right()
			&& m.patternCell(127).y > m.patternCell(15).y, "H16 at the bottom right");
		require(m.hitTest(r.x + 2.0f, r.y + 2.0f).kind == HitKind::MenuInside, "inside the popup, on no cell");
		require(m.hitTest(r.x - 4.0f, r.y + 20.0f).kind == HitKind::MenuOutside
			&& centreHit(m, m.patternButton()).kind == HitKind::MenuOutside, "outside the popup");
		m.showPattern(40);
		require(!m.patternsOpen() && m.shownPattern() == 40 && !m.following(), "a pattern chosen closes the popup");
		m.openPatterns();
		m.openMenu(0, 100.0f, true);
		require(!m.patternsOpen(), "the menu closes the patterns");
		m.closeMenu();

		// Length: the pattern shown, kept from 2 to the machine's 64.
		m.setMachinePattern(40);
		m.setView(makeView(40, 16));
		auto edit = m.lengthEdit(48);
		require(edit.kind == md::RamEdit::Kind::Length && edit.pattern == 40 && edit.value == 48, "length edit");
		require(m.lengthEdit(1).value == 2 && m.lengthEdit(99).value == 64, "length kept to what the machine takes");

		// A shorter pattern drops the picked trigs past its end.
		auto longer = makeView(40, 32);
		longer.trigs[0] = 1ull << 4 | 1ull << 20;
		m.setView(longer);
		m.clickCell(0, 20, false, false);
		m.clickCell(0, 4, true, false);
		require(m.picked().size() == 2, "two picked");
		longer.length = 16;
		m.setView(longer);
		require(m.picked() == trigs({{0, 4}}), "the trig past the end left the selection");
	}
}

int main()
{
	try
	{
		testMutes();
		testNamesAndContent();
		testSelection();
		testOpenTracks();
		testMenu();
		testEdits();
		testUndo();
		testClipboard();
		testMarksTravel();
		testTopBarAndMachines();
		testPages();
		testColours();
		testMonomachine();
		testMmParts();
		testPatterns(md::MachineModel::Machinedrum);
		testPatterns(md::MachineModel::Monomachine);
		std::cout << "mdSequencerModelTest: PASS\n";
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::cerr << "mdSequencerModelTest: " << _e.what() << '\n';
		return 1;
	}
}
