#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "mdLib/mdrambridge.h"

namespace mdJucePlugin
{
	struct MachineInfo;

	// The pattern board: a plugin-native view of a pattern, the one being played unless another is chosen, drawn over
	// the hardware panel. A top bar, then the tracks as rows, each trig a one-step cell. A track can be opened to show
	// what is chosen for it in its menu (the icon at its row's end): its marks under its row; and parameters as lanes
	// under them, with the value each trig plays and, at the lane's end, a slider with the parameter's name and value.
	// Beside them, in the column on the right, every open track shows the pages of sliders picked from the tabs over
	// that column, four by two as the machine's knobs are.
	// It reads and edits the pattern through md::RamBridge.
	//
	// There is no selected track. Two things are picked, either may be empty: trigs on any tracks, and sliders. Trigs say
	// where an edit goes: a slider on a track with picked trigs locks them, on one without it turns the kit. Sliders say
	// what moves: a drag on a picked one moves every picked one, whatever its track or parameter. A click picks one alone,
	// cmd/ctrl-click adds or drops one; for trigs shift-click picks the rectangle from the anchor, and a drag sweeps one.
	// A click on an empty step makes a trig there and leaves nothing picked, so the sliders stay the kit's until a trig
	// is picked by a click of its own; a double-click on a trig takes it away.
	//
	// Geometry is in dp from the board's top left. Free of RmlUi and JUCE, so it can be tested on its own.
	class SequencerModel
	{
	public:
		static constexpr float g_topBar = 44.0f;
		static constexpr float g_sliderWidth = 75.0f;	// a slider's whole travel, in a lane or a page
		static constexpr float g_sliderHeight = 16.0f;
		static constexpr float g_sliderGap = 3.0f;	// between a page's sliders
		static constexpr float g_pageRow = g_sliderHeight + g_sliderGap;
		static constexpr float g_sliderInset = 8.0f;	// a lane's slider, and the row's buttons, from the steps' end
		static constexpr float g_ruler = 30.0f;
		static constexpr float g_gutter = 96.0f;
		static constexpr float g_pageTab = 64.0f;	// a page's tab, narrower where they are many
		static constexpr float g_pageTabHeight = 20.0f;
		static constexpr float g_bottom = 8.0f;
		static constexpr float g_rowMax = 23.0f;
		static constexpr float g_rowMin = 18.0f;	// rows shrink to this before the board scrolls
		static constexpr float g_semitone = 6.0f;	// a note's height in the notes lane
		static constexpr int g_noteSpan = 13;	// the notes lane shows at least this many notes
		static constexpr int g_notes = -2;	// the param of an MM track's notes lane, as an item
		static constexpr int g_marks = -3;	// the param of an open track's marks: see Mark
		static constexpr float g_markRow = 13.0f;	// one mark's row
		static constexpr float g_laneMargin = 3.0f;	// a lane's values keep this far from its edges
		static constexpr int g_slidersPerRow = 4;
		static constexpr float g_pageGap = 4.0f;
		static constexpr float g_roomyStep = 18.0f;	// lanes print their locks' values from this step width on
		static constexpr uint8_t g_maxValue = 127;
		static constexpr int g_groupSize = 8;

		// The menu that chooses a track's parameters: a column per parameter group.
		static constexpr float g_menuPad = 6.0f;
		static constexpr float g_menuTitle = 24.0f;
		static constexpr float g_menuColumn = 176.0f;
		static constexpr float g_menuGap = 4.0f;
		static constexpr float g_menuRow = 20.0f;
		static constexpr int g_menuColumnsPerRow = 4;

		// The patterns, A01 to H16: a bank to a row, sixteen cells across in fours.
		static constexpr int g_patterns = 128;
		static constexpr int g_patternColumns = 16;
		static constexpr float g_patternCellWidth = 36.0f;
		static constexpr float g_patternCellHeight = 22.0f;
		static constexpr float g_patternGap = 2.0f;
		static constexpr float g_patternGroupGap = 6.0f;	// after every four
		static constexpr float g_patternLaunch = 13.0f;	// a cell's triangle, at its left
		static constexpr float g_lengthDrag = 4.0f;	// a step of length, dragging up or down
		static constexpr float g_speedRow = 22.0f;	// a speed in the speeds' menu

		// A track's colour menu: Auto, then the palette, eight to a row.
		static constexpr float g_swatch = 16.0f;
		static constexpr float g_swatchGap = 4.0f;
		static constexpr int g_swatchColumns = 8;
		static constexpr int g_colours = 16;

		struct Rect
		{
			float x = 0, y = 0, w = 0, h = 0;
			bool contains(const float _x, const float _y) const { return _x >= x && _x < x + w && _y >= y && _y < y + h; }
			bool empty() const { return w <= 0 || h <= 0; }
			float bottom() const { return y + h; }
			float right() const { return x + w; }
		};

		// The rows of an open track's marks. The MD's are accent, slide and swing, md::RamFlag's numbers. The MM's are
		// the trig's own parts, which of the amp envelope, the filter envelope and the LFOs it starts (a trig placed
		// with the trig keys starts all three), then slide and swing.
		enum class Mark : uint8_t
		{
			Accent,
			Slide,
			Swing,
			Amp,
			Filter,
			Lfo,
			Count
		};

		enum class HitKind
		{
			None,
			PlayButton,
			PanelButton,
			UndoButton,
			RedoButton,
			SaveKit,	// saves the working kit over its saved one
			AutoSave,	// the switch in it that has the machine do so by itself
			Fold,		// the triangle by a track's number: opens or closes the track
			Name,		// by a track's name, off its button
			Choice,		// the sliders icon at the end of a track's row: opens its menu of marks and lanes
			Cell,		// a step in a track's row, with or without a trig
			Lane,		// a trig's segment in a lane
			Slider,		// a slider: at a lane's end, or in a page
			Mute,		// a track's mute button, at its row's end
			Solo,		// its solo button
			Note,		// a step in the notes lane, at a note (param), with or without the trig's note there
			MenuOutside,	// anywhere outside the open menu: closes it
			MenuInside,		// in the menu, on nothing in particular
			MenuToggle,		// in the menu: a parameter's row, its lane
			MenuMarks,		// in the menu: the marks' row
			Launch,		// the triangle by the pattern's name: the machine plays the pattern shown
			Patterns,	// the pattern's name: opens the patterns
			PageTab,	// over the pages' column: a page's name (group), to show it on every open track
			Follow,		// the machine's pattern, while the board shows another: shows it, and follows it again
			Length,		// the pattern's length: a drag sets it
			PatternCell,	// in the patterns: a pattern's name, to show it
			PatternLaunch,	// in the patterns: its triangle, to play it
			Mark,		// a step in an open track's marks, in a mark's row (param: Mark)
			MarkAll,	// MD: a mark's switch to the pattern-wide mask, which plays for every track
			Speed,		// the pattern's speed: opens the speeds
			SpeedCell,	// in the speeds: one (param), to take
			Swing,		// its swing amount: a drag sets it
			Accent,		// MD: its accent amount: a drag sets it
			Tempo,		// the machine's tempo: a drag sets it
			Machine,	// a track's name, a button: opens the machines; a right-click opens its colours
			MachineCell,	// in the machines: one (param: its id), to put on the track
			ColourCell	// in a track's colours: one (param: its place in the palette, -1 for Auto)
		};

		// The ruler's row stands for every track: Fold and Choice there have track -1.
		struct Hit
		{
			HitKind kind = HitKind::None;
			int track = -1;
			int step = -1;
			int param = -1;
			int group = -1;		// PageTab
			float bottom = 0;	// Choice: where a menu opened from here goes
			int pattern = -1;	// Launch, Follow, PatternCell, PatternLaunch

			bool operator==(const Hit& _o) const
			{
				return kind == _o.kind && track == _o.track && step == _o.step && param == _o.param && group == _o.group
					&& pattern == _o.pattern;
			}
			bool operator!=(const Hit& _o) const { return !(*this == _o); }
		};

		struct Trig
		{
			int track = -1;
			int step = -1;

			bool operator==(const Trig& _o) const { return track == _o.track && step == _o.step; }
			bool operator<(const Trig& _o) const { return track != _o.track ? track < _o.track : step < _o.step; }
		};

		// A picked slider: a track's parameter, wherever its slider shows.
		struct SliderPick
		{
			int track = -1;
			int param = -1;

			bool operator==(const SliderPick& _o) const { return track == _o.track && param == _o.param; }
			bool operator<(const SliderPick& _o) const { return track != _o.track ? track < _o.track : param < _o.param; }
		};

		// What a track shows while open: its marks; and lanes, as lock parameter numbers in order, each with its slider
		// at its end.
		struct TrackView
		{
			bool open = false;
			bool opened = false;	// once: from then on its lanes are the ones chosen, even none
			bool marks = false;
			std::vector<uint8_t> lanes;

			bool operator==(const TrackView& _o) const
			{
				return open == _o.open && opened == _o.opened && marks == _o.marks && lanes == _o.lanes;
			}
		};

		// A page of sliders as drawn: a group's parameters the track's machine has, each where its knob is.
		struct PageSlider
		{
			int param = -1;
			Rect rect;
		};

		struct Page
		{
			int group = -1;
			Rect panel;
			std::vector<PageSlider> sliders;
		};

		// A row of the timeline: a track's row (param -1), its notes lane (g_notes) or one of its lanes.
		struct Item
		{
			int track = -1;
			int param = -1;
			float y = 0;
			float h = 0;
		};

		// A rectangle being swept, in dp.
		struct Band
		{
			float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		};

		struct Group
		{
			std::string name;
			int first = 0;
		};

		// A slider's state: over the track's selected trigs, or with none the kit's value.
		struct SliderState
		{
			bool selected = false;	// the track has selected trigs
			bool locked = false;	// some of them have a lock
			int lo = -1;
			int hi = -1;
		};

		// One slider's share of an edit: its track's selected trigs' locks, from where they were, or else its kit value.
		struct PlanRow
		{
			int track = -1;
			std::vector<int> steps;
			std::vector<int> start;
			int kit = -1;	// the kit's value, where the edit is the kit's
			int param = -1;
		};

		struct MenuItem
		{
			int param = -1;
			Rect row;
		};

		struct MenuColumn
		{
			int group = -1;
			MenuItem heading;	// param -1: the group's name
			std::vector<MenuItem> items;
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
		int playStep() const;	// on the pattern shown, while the machine plays it
		bool playing() const { return m_playing; }

		// Patterns. The board shows the machine's pattern and follows it as it changes, until another is chosen;
		// choosing the machine's own again, or the machine coming to the one shown, follows it again. Chosen while the
		// machine is stopped, a pattern is launched too. A pattern
		// launched is sent to the machine, which takes it at once while stopped and at the playing pattern's end while
		// playing; until then it is cued.
		void setMachinePattern(int _pattern);
		int machinePattern() const { return m_machinePattern; }
		int shownPattern() const { return m_follow ? m_machinePattern : m_shownPattern; }	// -1 until known
		bool following() const { return m_follow; }
		void showPattern(int _pattern);
		int watchedPattern() const;	// for md::RamBridge::watchPattern
		bool wants(const md::RamPatternView& _view) const { return _view.pattern == shownPattern(); }
		void cue(int _pattern);
		void clearCue() { m_cued = -1; }
		int cued() const { return m_cued; }
		void openPatterns();
		void closePatterns() { m_patternsOpen = false; }
		bool patternsOpen() const { return m_patternsOpen; }
		// The bar, from the left: the machine's name, play and the machine's tempo; the pattern, its launch and name one
		// button; its length, speed, swing and (MD) accent; the lock count. Values are fields: a drag up or down sets
		// one, a double-click types one.
		Rect tempoBox() const { return {172.0f, 10.0f, 80.0f, 24.0f}; }
		Rect launchButton() const { return {268.0f, 10.0f, 24.0f, 24.0f}; }
		Rect patternButton() const { return {293.0f, 10.0f, 53.0f, 24.0f}; }	// one button with the launch
		Rect lengthBox() const { return {364.0f, 10.0f, 62.0f, 24.0f}; }
		Rect speedBox() const { return {430.0f, 10.0f, 50.0f, 24.0f}; }	// a button: opens the speeds
		Rect swingBox() const { return {484.0f, 10.0f, 76.0f, 24.0f}; }
		Rect accentBox() const;	// empty on the MM, which has no accent
		float locksX() const { return hasNotes() ? 576.0f : 646.0f; }	// the lock count, after the values
		int speed() const { return hasView() ? m_view.tempoMultiplier : 0; }
		int speeds() const { return hasNotes() ? 2 : 4; }
		static const char* speedName(int _speed);	// 1x, 2x, 3/4x, 3/2x
		int swing() const { return hasView() ? m_view.swing : 50; }	// percent
		int accent() const;	// MD: 0-15, as the panel shows it
		int tempo() const { return hasView() ? m_view.tempo : 0; }	// bpm x 24
		md::RamEdit speedEdit(int _speed) const;
		md::RamEdit swingEdit(int _percent) const;	// kept to 50-80
		md::RamEdit accentEdit(int _level) const;	// kept to 0-15
		// The speeds, a menu under the speed's button.
		void openSpeeds();
		void closeSpeeds() { m_speedsOpen = false; }
		bool speedsOpen() const { return m_speedsOpen; }
		Rect speedsRect() const;
		Rect speedCell(int _speed) const;

		// The machines: opened from a track's name, every machine the firmware has, one to put on the track. The
		// MD's drums stand by instrument (rows) and family (columns); its other machines, and the MM's, by family.
		struct MachineCell
		{
			int id = 0;
			std::string family;	// as in "TRX"
			std::string name;	// the rest, as in "XT"
			std::string label;	// what the cell says, as in "Tom"
			Rect rect;
		};
		struct MachineHeading
		{
			std::string text;	// a row's name, as in "Bass drum", or a column's, as in "TRX"
			std::string detail;	// after a column's name, as in "analog"
			Rect rect;
			bool column = false;
		};
		void openMachines(int _track);
		void closeMachines() { m_machinesTrack = -1; }
		int machinesTrack() const { return m_machinesTrack; }
		Rect machinesRect() const;
		std::vector<MachineCell> machineCells() const;
		std::vector<MachineHeading> machineHeadings() const;
		Rect machineButton(int _track) const;	// the track's name, after its number
		int machineId(int _track) const;	// -1 unknown
		Rect followButton() const;	// empty while following; by the kit's button
		Rect patternsRect() const;
		Rect patternCell(int _pattern) const;

		// Pattern content.
		int steps() const;	// the pattern's length, 1 to 64
		// On the MM a trig is any of its parts, or its note trig alone: a trigless trig.
		bool trig(int _track, int _step) const;
		bool hasLocks(int _track, int _param) const;
		std::vector<uint8_t> lockedParams(int _track) const;
		std::optional<uint8_t> lock(int _track, int _step, int _param) const;
		int base(int _track, int _param) const;	// the kit's value, or -1
		int value(int _track, int _step, int _param) const;	// the lock, else the kit's value, or -1
		int lockCount() const { return m_view.rowCount; }
		int lockLimit() const { return m_layout.lockRows; }

		// Names. Synthesis parameters take the knob names of the track's machine, and a machine's unused knobs none.
		std::string trackName(int _track) const;	// the machine, as in "TRX-BD", or "Track 1"

		// Notes, on the MM: each trig plays one, and an open track shows them in its notes lane, a piano roll.
		bool hasNotes() const { return m_model == md::MachineModel::Monomachine; }
		int note(int _track, int _step) const;	// the trig's note, or -1
		void expectNote(int _track, int _step, int _note);	// a note just sent, before the machine shows it
		static std::string noteName(int _note);	// as Live names them: 60 is C3

		// Mutes and solos. Mutes are the machine's own, global and kept by it; solo is the board's, done with them:
		// while any track is soloed every other one is muted on the machine too, and the mutes set here are kept to
		// be put back. When the machine's mutes change some other way (its panel), they are taken as they are.
		bool muted(int _track) const;	// its mute is on
		bool soloed(int _track) const;
		bool silent(int _track) const;	// muted on the machine, by its own mute or by another's solo
		uint16_t wantedMutes() const;	// what the machine's mutes are to be
		// Changed here, and not known to have reached the machine: until settleMutes() what it has is not taken over, as
		// it may be on the way from one change to the next.
		bool mutesPending() const { return m_mutesPending; }
		void clickMute(int _track);
		// Solo is exclusive, as in Live: a click solos the track alone, or ends its solo; _add adds or drops it.
		void clickSolo(int _track, bool _add);
		void settleMutes();	// all sent has arrived: the machine's are taken, which are the wanted ones if it took them
		std::string kitName() const;
		// The working kit's number, 0-based and -1 until known, and whether it plays differently from its saved one.
		int kitNumber() const { return hasView() ? m_view.kit.number : -1; }
		bool kitUnsaved() const { return hasView() && m_view.kit.unsaved; }
		// Whether the working kit is saved by itself as it changes.
		void setAutoSaveKit(const bool _on) { m_autoSaveKit = _on; }
		bool autoSaveKit() const { return m_autoSaveKit; }
		std::string label(int _track, int _param) const;
		bool bipolar(int _param) const;	// shown from -64 to 63, with 64 as zero
		std::string valueText(int _param, int _value) const;
		std::string rangeText(int _param, int _lo, int _hi) const;
		// Track colours: each track its own, from a palette without mute's and solo's colours, unless one is chosen in
		// its colour menu (a right-click on its name).
		uint32_t trackColour(int _track) const;	// 0xrrggbb
		uint32_t autoColour(int _track) const;	// the palette's, by the track's place
		uint32_t ownColour(int _track) const;	// the one chosen, or 0
		static uint32_t paletteColour(int _index);	// as the menu has them
		void setTrackColour(int _track, uint32_t _rgb);	// 0: auto
		void openColours(int _track);
		void closeColours() { m_coloursTrack = -1; }
		int coloursTrack() const { return m_coloursTrack; }
		Rect coloursRect() const;
		Rect colourCell(int _index) const;	// -1: Auto
		std::vector<Group> groups() const;
		std::vector<int> slots(int _track, int _group) const;	// the group's parameters the track's machine has

		// Selection, of two things: trigs say where an edit goes, and sliders what it moves.
		const std::vector<Trig>& picked() const { return m_picked; }
		bool isPicked(int _track, int _step) const;
		std::vector<int> pickedSteps(int _track) const;
		// The trigs a lane edit on this one moves: the selected trigs whose parameter has its name, if it is selected.
		std::vector<Trig> lanePairs(int _track, int _step, int _param) const;
		const std::optional<Trig>& anchor() const { return m_anchor; }
		void clearSelection();	// the trigs
		// A click on a step: on a trig, picks it alone; _add picks or drops it; _range picks the rectangle from the
		// anchor. On an empty step, clears the trigs unless _add.
		void clickCell(int _track, int _step, bool _add, bool _range);
		// A trig or note just sent to the step: nothing is picked any more, and a paste goes there.
		void trigMade(int _track, int _step);
		// The same, but it is picked, alone unless _add, once the machine has it.
		void pickMade(int _track, int _step, bool _add);
		// Sweeping a rectangle: picks _base plus every trig whose cell it touches.
		void sweep(const Band& _band, const std::vector<Trig>& _base);
		// Sliders: a click on one picks it alone, _add picks or drops it. A drag on a picked slider moves every picked
		// one by the same amount, a drag on any other that one alone; on a track with picked trigs it locks them, on
		// one without it turns the kit. A slider stays picked while it shows, at a lane's end or in a page.
		const std::vector<SliderPick>& pickedSliders() const { return m_pickedSliders; }
		bool isSliderPicked(int _track, int _param) const;
		bool showsSlider(int _track, int _param) const;
		void clickSlider(int _track, int _param, bool _add);
		void clearSliders();
		std::vector<SliderPick> sliderTargets(int _track, int _param) const;	// what a drag on this one moves
		void endSweep();	// the cursor goes to the selection's top left
		const std::optional<Band>& band() const { return m_band; }

		// What each track shows. Opening a track for the first time gives it its locked parameters as lanes.
		const TrackView& trackView(int _track) const;
		void setTrackView(int _track, TrackView _view);
		TrackView defaults(int _track) const;
		// Opens or closes the track; _all, every track. Track -1 opens every track unless all are open, and then closes
		// them.
		void toggleTrack(int _track, bool _all);
		bool allOpen() const;
		std::string saveTracks() const;
		void loadTracks(const std::string& _text);
		uint32_t tracksRevision() const { return m_tracksRevision; }	// changes whenever what a track shows does

		// The pages of sliders, the same on every open track: the machine's own (synthesis) page at first. A click on a
		// page's tab shows it alone, _add adds or drops it; one always shows. With every track closed, it opens them all.
		const std::vector<uint8_t>& shownPages() const { return m_shownPages; }
		bool showsPage(int _group) const;
		void clickPage(int _group, bool _add);
		Rect pageTab(int _group) const;	// in the ruler's row, over the pages' column

		// The menu that chooses what a track shows, its marks and lanes; for track -1, every track's. Chosen on a closed
		// track, either opens it with that alone.
		void openMenu(int _track, float _bottom, bool _right);
		void closeMenu() { m_menu.reset(); }
		bool menuOpen() const { return m_menu.has_value(); }
		int menuTrack() const { return m_menu ? m_menu->track : -1; }
		bool menuRight() const { return m_menu && m_menu->right; }	// opened from the sliders icon
		std::vector<int> menuTracks() const;
		std::string menuTitle() const;
		Rect menuRect() const;
		std::vector<MenuColumn> menuColumns() const;
		Rect menuMarks() const;	// the marks' row, over the columns
		bool menuShows(int _param) const;	// every menu track with the parameter shows it as a lane
		bool menuShowsMarks() const;	// and every one its marks
		bool menuLit(int _track) const;	// the menu chooses for this track
		// The menu's toggles, on the menu's tracks: a parameter's lane, the marks.
		void chooseParam(int _param);
		void chooseMarks();

		// Pointer: what it is over, or what a drag holds; lit() is true for the labels of what an action there would
		// move, or whose choice it would open.
		void setHover(const Hit& _hit) { m_hover = _hit; }
		const Hit& hover() const { return m_hover; }
		bool lit(int _track, int _param) const;

		// Undo and redo. Each gesture's edits make one step, kept as the trig, note and locks of every step it touched
		// and every kit value it moved, before and after it: undoing puts back the "before", so a trig taken away comes
		// back with its locks, and redoing the "after". Only while the board shows the step's pattern.
		struct KitSet
		{
			int track = -1;
			int param = -1;
			int value = 0;
		};
		// Beyond a track's parameters, the MD's kit has its LFO's settings, param g_lfoSetting and up, and with track -1
		// the master effects' (md::RamKitView has both).
		static constexpr int g_lfoSetting = 64;
		// A machine to put on a track, and the settings to send right after it.
		struct MachineRestore
		{
			int track = -1;
			int machine = -1;
			std::vector<KitSet> sets;
			bool undone = false;	// the kit is to end up as kit; a machine put on again does by itself what it did
			md::RamKitView kit;		// as it was before the machine was changed
			md::RamKitView now;		// as it is, before this
		};
		struct Restore
		{
			std::vector<md::RamEdit> edits;	// in order
			std::vector<KitSet> kits;
			std::optional<MachineRestore> machine;
		};
		void recordEdit(const md::RamEdit& _edit);	// as it is sent
		void recordKit(int _track, int _param, int _value);
		// A machine put on a track, as it is sent: a step of its own. The machine resets the track's synthesis page, and
		// some of the MD's control machines move other settings too; undoing puts all of them back.
		void recordMachine(int _track, int _machine);
		// What a restored machine left other than it should be, once it is on: one of the MD's control machines put back
		// moves other tracks' settings again.
		std::vector<KitSet> kitRepairs(const MachineRestore& _restored) const;
		void endChange();	// the gesture is over
		bool canUndo() const;
		bool canRedo() const;
		Restore undo();
		Restore redo();

		// What a step holds: its trig, the trig's note and its locks.
		struct StepState
		{
			bool trig = false;
			int note = -1;	// MM
			std::vector<std::pair<uint8_t, uint8_t>> locks;	// parameter and value, by parameter
			uint8_t marks = 0;	// bit by Mark: the track's own accent, slide and swing, trig or not; the MM trig's parts
			bool noteTrig = false;	// MM: the step's note trig, which a full trig has and a trigless one keeps

			bool operator==(const StepState& _o) const
			{
				return trig == _o.trig && note == _o.note && locks == _o.locks && marks == _o.marks
					&& noteTrig == _o.noteTrig;
			}
		};
		StepState stepState(int _track, int _step) const;

		// Copy, paste and moving. A copy keeps each selected trig with its note and locks, from the selection's top
		// left; a paste puts that corner at the cursor, the cell last clicked, and moves the cursor on past what it
		// pasted, whole beats at a time, so pasting again carries on. With no cell clicked since another pattern was
		// shown, it goes to the tracks and steps it was copied from. What lands joins the selection once the machine
		// has it. A paste or move that needs more lock rows than the machine has is refused whole: nullopt.
		bool copySelection();
		bool hasClipboard() const { return !m_clipboard.empty(); }
		const std::optional<Trig>& cursor() const { return m_cursor; }
		std::optional<Trig> pasteAt() const;	// where a paste goes; none with nothing to paste
		std::optional<std::vector<md::RamEdit>> pasteEdits();
		std::vector<md::RamEdit> deleteEdits();	// the selected trigs taken away
		// The selection moved by whole tracks and steps, kept inside the pattern; with _copy, a copy, the originals
		// left where they are.
		void clampMove(int& _tracks, int& _steps) const;
		std::optional<std::vector<md::RamEdit>> moveEdits(int _tracks, int _steps, bool _copy);
		// While a drag moves the selection: where it would land, for the board to show.
		struct MovePreview
		{
			int tracks = 0;
			int steps = 0;
			bool copy = false;
		};
		void setMovePreview(const std::optional<MovePreview>& _preview) { m_movePreview = _preview; }
		const std::optional<MovePreview>& movePreview() const { return m_movePreview; }

		// Values and edits.
		SliderState sliderState(int _track, int _param) const;
		std::vector<PlanRow> sliderPlan(int _track, int _param) const;
		std::vector<PlanRow> lanePlan(int _track, int _step, int _param) const;
		std::vector<std::pair<Trig, int>> sliderUnlocks(int _track, int _param) const;	// trigs and parameters

		// Geometry.
		// The sliders' column, on the right: the pages four sliders across, and the scroll bar.
		float columnWidth() const;
		float timelineWidth() const { return m_width - columnWidth(); }
		// Right of the steps: a track's mute, solo and sliders icon; each lane's slider.
		float rightWidth() const { return g_sliderInset + g_sliderWidth + 8.0f; }
		float stepsWidth() const { return timelineWidth() - g_gutter - rightWidth(); }
		float stepWidth() const;
		float stepX(int _step) const;
		float stepAt(float _x) const;	// in steps, clamped to the pattern
		float rowsTop() const { return g_topBar + g_ruler; }
		float rowsBottom() const { return m_height - g_bottom; }	// where the rows' room ends
		float rowHeight() const { return m_rowHeight; }
		float rowTop(int _track) const;
		float trackBottom(int _track) const;	// below its row and lanes, or its pages
		float contentBottom() const { return m_contentBottom - m_scroll; }
		const std::vector<Item>& items() const { return m_items; }	// unscrolled: subtract scroll()
		const std::vector<uint8_t>& lanes(int _track) const;	// as drawn: none while closed
		// Lanes are as tall as trig rows.
		float laneHeight() const { return m_rowHeight; }
		float laneTravel() const { return m_rowHeight - 2 * g_laneMargin; }	// from a lane's lowest value to its highest
		float laneTop(int _track, int _lane) const;
		float laneValueY(float _laneTop, int _value) const;
		int laneValueAt(float _laneTop, float _y) const;
		Rect cell(int _track, int _step) const;
		Rect trigRect(int _track, int _step) const;
		float sliderX() const { return g_gutter + stepsWidth() + g_sliderInset; }	// where the lanes' sliders start
		Rect sliderRect(int _track, int _lane) const;	// a lane's slider, at its end
		Rect muteRect(int _track) const;
		Rect soloRect(int _track) const;
		// The notes lane: the notes from noteLow() at its bottom to noteHigh() at its top, one g_semitone each.
		float notesTop(int _track) const { return marksTop(_track) + marksHeight(_track); }
		// Marks: under an open track's row, a row of steps for each Mark the machine has: on the MD accent, slide and
		// swing, on the MM amp, filter, LFO, slide and swing. On the MD each plays from the track's own steps, or with
		// its switch on from the pattern's, the same for every track. They show from the track's menu.
		bool showsMarks(int _track) const { return trackView(_track).open && trackView(_track).marks; }
		int markRows() const { return hasNotes() ? 5 : 3; }
		Mark markFlag(int _row) const;
		float marksTop(int _track) const { return rowTop(_track) + m_rowHeight; }
		float marksHeight(int _track) const;	// zero while closed
		Rect markCell(int _track, int _row, int _step) const;
		Rect markAllRect(int _track, int _row) const;	// MD: the switch, in the sliders' column
		bool mark(int _track, int _step, Mark _mark) const;	// as it plays
		bool markAll(Mark _mark) const;	// MD: the pattern's steps play for every track
		// The steps that play. On the MM taking away the last part of a trig with no note trig takes the trig away,
		// locks and all, so none are left on a step that has nothing.
		md::RamEdit markEdit(int _track, int _step, Mark _mark, bool _on) const;
		md::RamEdit markAllEdit(Mark _mark, bool _on) const;
		// MM: a trig that starts only some of amp, filter and LFO, or none of them (a trigless trig).
		bool partial(int _track, int _step) const;
		float notesHeight(int _track) const;	// zero while closed, and on the MD
		int noteLow(int _track) const;
		int noteHigh(int _track) const;
		float noteY(int _track, int _note) const;	// the top of the note's row
		int noteAt(int _track, float _y) const;
		Rect noteRect(int _track, int _step) const;	// the trig's note; empty without one
		float pagesHeight(int _track) const;	// the track's pages, stacked
		std::vector<Page> pages(int _track) const;	// as drawn
		float scroll() const { return m_scroll; }
		float maxScroll() const;
		void scrollBy(float _dy);
		Rect scrollTrack() const;	// empty unless the board scrolls
		Rect scrollThumb() const;
		Rect playButton() const;
		Rect panelButton() const;
		Rect undoButton() const;	// left of the lock count
		Rect redoButton() const;
		Rect saveKitButton() const;	// left of undo, one button with the switch for saving by itself
		Rect autoSaveButton() const;
		float choiceX() const { return sliderX() + g_sliderWidth - 8.0f; }	// the sliders icon's centre, after solo
		Hit hitTest(float _x, float _y) const;

		// Edits for the bridge.
		md::RamEdit trigEdit(int _track, int _step, bool _on) const;
		// The step's note: a trig's, which keeps its parts (a trigless one stays trigless), or a new trig's with it.
		md::RamEdit noteEdit(int _track, int _step, int _note) const;
		// A lock goes on a step with a trig only, as on the machine.
		std::optional<md::RamEdit> lockEdit(int _track, int _step, int _param, int _value) const;
		std::optional<md::RamEdit> unlockEdit(int _track, int _step, int _param) const;
		md::RamEdit lengthEdit(int _length) const;	// for the pattern shown, kept to what the machine takes

		static std::string paramName(md::MachineModel _model, int _param);
		static std::string patternName(int _pattern);

	private:
		struct Menu
		{
			int track = -1;
			float bottom = 0;
			bool right = false;
		};

		const MachineInfo* machine(int _track) const;
		std::vector<uint8_t> shown(int _track, const std::vector<uint8_t>& _params) const;
		std::vector<MenuColumn> menuLayout(Rect& _rect, Rect* _marks = nullptr) const;
		Hit patternsBarHit(float _x, float _y) const;
		Hit patternsHit(float _x, float _y) const;
		Hit speedsHit(float _x, float _y) const;
		Hit coloursHit(float _x, float _y) const;
		void closePopups();	// the menu, patterns, speeds, machines and colours
		void relayout();
		TrackView& openForChoice(int _track);	// a closed track opens showing nothing yet
		std::vector<Page> layPages(int _track) const;	// from the track's top
		void tracksChanged();
		uint8_t noteFor(int _track, int _step) const;
		uint16_t trackMask() const { return static_cast<uint16_t>((1u << m_tracks) - 1); }
		void adoptMutes();

		struct StepChange
		{
			int track = -1;
			int step = -1;
			StepState before;
			StepState after;
		};
		struct KitChange
		{
			int track = -1;
			int param = -1;
			int before = -1;
			int after = -1;
		};
		struct MachineChange
		{
			int track = -1;
			int before = -1;
			int after = -1;
			md::RamKitView kit;			// before
			std::vector<KitSet> moved;	// off the track's synthesis page, with the values from before
			bool seen = false;			// the kit has the machine, so moved is known
		};
		struct Change
		{
			int pattern = -1;
			std::vector<StepChange> steps;
			std::vector<KitChange> kits;
			std::optional<MachineChange> machine;
		};
		void pushChange(Change&& _change);
		void watchMachines();
		// Calls _f(track, param) for every setting of the kit, and what a kit has for one.
		template<typename F> void forEachKitSetting(F&& _f) const;
		static int kitSetting(const md::RamKitView& _kit, int _track, int _param);
		static constexpr size_t g_undoDepth = 100;
		Restore restore(const Change& _change, bool _undo) const;
		uint64_t mmBits(int _track, md::RamMmTrig _block) const;	// MM: a trig block of the pattern shown
		struct Placed
		{
			int track = 0;
			int step = 0;
			StepState state;
			int from = -1;	// the track it was on
		};
		// Edits that put each step's state where it says and take away the trigs on _clear (unless placed over).
		std::optional<std::vector<md::RamEdit>> placeEdits(const std::vector<Placed>& _place,
			const std::vector<Trig>& _clear) const;

		const md::MachineModel m_model;
		const md::RamBridgeLayout& m_layout;
		const int m_tracks;
		const float m_width;
		const float m_height;
		md::RamPatternView m_view;
		int m_step = -1;
		bool m_playing = false;
		int m_machinePattern = -1;
		int m_shownPattern = -1;
		bool m_follow = true;
		bool m_autoSaveKit = false;
		int m_cued = -1;
		bool m_patternsOpen = false;
		bool m_speedsOpen = false;
		int m_machinesTrack = -1;
		int m_coloursTrack = -1;
		std::array<uint32_t, 16> m_colours{};	// chosen; 0: auto
		std::vector<MachineCell> machineLayout(Rect& _rect, std::vector<MachineHeading>* _headings = nullptr) const;
		Hit machinesHit(float _x, float _y) const;

		std::vector<Trig> m_picked;	// sorted
		std::vector<SliderPick> m_pickedSliders;	// sorted
		std::optional<Trig> m_anchor;
		std::optional<Band> m_band;

		std::array<TrackView, 16> m_trackViews{};
		std::vector<uint8_t> m_shownPages{0};	// sorted, never empty
		uint32_t m_tracksRevision = 0;
		std::optional<Menu> m_menu;
		Hit m_hover;
		uint16_t m_userMutes = 0;
		uint16_t m_solos = 0;
		bool m_mutesPending = false;
		std::optional<Change> m_change;	// the gesture's, so far
		std::vector<Change> m_undo;
		std::vector<Change> m_redo;
		std::vector<Placed> m_clipboard;	// from the copy's top left
		Trig m_copiedAt;	// that top left
		std::optional<Trig> m_cursor;
		std::vector<Trig> m_pendingPick;	// pasted or moved, to join the selection once they are trigs
		std::optional<MovePreview> m_movePreview;

		// Layout, from what the tracks show; unscrolled.
		float m_rowHeight = g_rowMax;
		std::array<float, 16> m_rowTop{};
		std::array<float, 16> m_trackBottom{};
		std::array<std::vector<uint8_t>, 16> m_lanes{};	// what each track's lanes and pages are, as drawn
		std::array<std::vector<Page>, 16> m_pages{};
		std::array<float, 16> m_notesHeight{};
		std::array<int, 16> m_noteLow{};
		std::array<int, 16> m_noteHigh{};
		float m_contentBottom = 0;
		float m_scroll = 0;
		std::vector<Item> m_items;
	};
}
