#pragma once

#include <array>
#include <cstdint>
#include <functional>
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
	// what is chosen for it: parameters as lanes under its row, with the value each trig plays and, at the lane's end, a
	// slider with the parameter's name and value; and pages of sliders, four by two as the machine's knobs are, in the
	// column on the right beside the row and its lanes. It reads and edits the pattern through md::RamBridge.
	//
	// There is no selected track. The selection is a set of trigs on any tracks, plus tracks picked by name, and either
	// may be empty; an edit on a selected track reaches every selected track. A click picks a trig, cmd/ctrl-click adds
	// or drops one, shift-click picks the rectangle from the anchor to it, and a drag sweeps a rectangle over the rows.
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
		static constexpr float g_pageToggle = 9.0f;	// a page's toggle, by a track's row in the sliders' column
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
			Fold,		// the arrow by a track's number: opens or closes the track
			Name,		// a track's name
			Choice,		// the sliders icon at the end of a track's row: opens its choice of lanes and pages
			Cell,		// a step in a track's row, with or without a trig
			Lane,		// a trig's segment in a lane
			Slider,		// a slider: at a lane's end, or in a page
			Mute,		// a track's mute button, at its row's end
			Solo,		// its solo button
			Page,		// one of its page toggles, in the sliders' column: shows or hides the group's page
			Note,		// a step in the notes lane, at a note (param), with or without the trig's note there
			MenuOutside,	// anywhere outside the open menu: closes it
			MenuInside,		// in the menu, on nothing in particular
			MenuToggle,		// in the menu: a parameter's row, its lane
			Launch,		// the triangle by the pattern's name: the machine plays the pattern shown
			Patterns,	// the pattern's name: opens the patterns
			Follow,		// the machine's pattern, while the board shows another: shows it, and follows it again
			Length,		// the pattern's length: a drag sets it
			PatternCell,	// in the patterns: a pattern's name, to show it
			PatternLaunch,	// in the patterns: its triangle, to play it
			Mark,		// a step in an open track's marks, in a mark's row (param: Mark)
			MarkAll,	// MD: a mark's switch to the pattern-wide mask, which plays for every track
			Speed,		// the pattern's speed: a click takes the next
			Swing,		// its swing amount: a drag sets it
			Accent,		// MD: its accent amount: a drag sets it
			Tempo,		// the machine's tempo: a drag sets it
			Machine,	// the arrow after a track's name: opens the machines
			MachineCell	// in the machines: one (param: its id), to put on the track
		};

		// The ruler's row stands for every track: Fold, Choice and Page there have track -1.
		struct Hit
		{
			HitKind kind = HitKind::None;
			int track = -1;
			int step = -1;
			int param = -1;
			int group = -1;		// Page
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

		// What a track shows: lanes, as lock parameter numbers, each with its slider at its end; and pages of sliders, as
		// group numbers. Both in order.
		struct TrackView
		{
			bool open = false;
			std::vector<uint8_t> lanes;
			std::vector<uint8_t> pages;

			bool operator==(const TrackView& _o) const { return open == _o.open && lanes == _o.lanes && pages == _o.pages; }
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

		// One track's share of an edit: its selected trigs' locks, from where they were, or else its kit value.
		struct PlanRow
		{
			int track = -1;
			std::vector<int> steps;
			std::vector<int> start;
			int kit = -1;	// the kit's value, where the edit is the kit's
		};

		struct MenuItem
		{
			int param = -1;
			Rect row;
		};

		struct MenuColumn
		{
			int group = -1;
			MenuItem heading;	// param -1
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
		// choosing the machine's own again, or the machine coming to the one shown, follows it again. A pattern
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
		Rect launchButton() const { return {176.0f, 10.0f, 24.0f, 24.0f}; }
		Rect patternButton() const { return {201.0f, 10.0f, 53.0f, 24.0f}; }	// one button with the launch
		Rect lengthBox() const { return {258.0f, 10.0f, 62.0f, 24.0f}; }
		// The pattern's speed, swing and (MD) accent, after its length; the tempo, the machine's, by undo.
		Rect speedBox() const { return {324.0f, 10.0f, 38.0f, 24.0f}; }
		Rect swingBox() const { return {366.0f, 10.0f, 70.0f, 24.0f}; }
		Rect accentBox() const;	// empty on the MM, which has no accent
		Rect tempoBox() const;
		float tabsX() const { return followButtonX() + 52.0f + 10.0f; }	// Song and Pattern
		int speed() const { return hasView() ? m_view.tempoMultiplier : 0; }
		int speeds() const { return hasNotes() ? 2 : 4; }
		static const char* speedName(int _speed);	// 1x, 2x, 3/4x, 3/2x
		int swing() const { return hasView() ? m_view.swing : 50; }	// percent
		int accent() const;	// MD: 0-15, as the panel shows it
		int tempo() const { return hasView() ? m_view.tempo : 0; }	// bpm x 24
		md::RamEdit speedEdit(int _speed) const;
		md::RamEdit swingEdit(int _percent) const;	// kept to 50-80
		md::RamEdit accentEdit(int _level) const;	// kept to 0-15

		// The machines: opened from a track's arrow, every machine the firmware has, one to put on the track. The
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
		Rect machineArrow(int _track) const;	// after the track's name
		int machineId(int _track) const;	// -1 unknown
		Rect followButton() const;	// empty while following
		float followButtonX() const { return hasNotes() ? 440.0f : 506.0f; }
		Rect patternsRect() const;
		Rect patternCell(int _pattern) const;

		// Pattern content.
		int steps() const;	// the pattern's length, 1 to 64
		// On the MM a trig is any of its parts, or its note trig alone: a trigless trig.
		bool trig(int _track, int _step) const;
		bool locked(int _track, int _step) const;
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
		static std::string noteName(int _note);	// as Live names them: 60 is C3

		// Mutes and solos. Mutes are the machine's own, global and kept by it; solo is the board's, done with them:
		// while any track is soloed every other one is muted on the machine too, and the mutes set here are kept to
		// be put back. When the machine's mutes change some other way (its panel), they are taken as they are.
		bool muted(int _track) const;	// its mute is on
		bool soloed(int _track) const;
		bool silent(int _track) const;	// muted on the machine, by its own mute or by another's solo
		uint16_t wantedMutes() const;	// what the machine's mutes are to be
		bool mutesPending() const { return m_mutesPending; }	// they are not yet
		void clickMute(int _track);
		// Solo is exclusive, as in Live: a click solos the track alone, or ends its solo; _add adds or drops it.
		void clickSolo(int _track, bool _add);
		void settleMutes();	// the machine did not take them: take its own
		std::string kitName() const;
		std::string label(int _track, int _param) const;
		bool bipolar(int _param) const;	// shown from -64 to 63, with 64 as zero
		std::string valueText(int _param, int _value) const;
		std::string rangeText(int _param, int _lo, int _hi) const;
		uint32_t trackColour(int _track) const;	// 0xrrggbb, by machine family
		std::vector<Group> groups() const;
		std::vector<int> slots(int _track, int _group) const;	// the group's parameters the track's machine has

		// Selection.
		const std::vector<Trig>& picked() const { return m_picked; }
		const std::vector<int>& pickedTracks() const { return m_pickedTracks; }	// picked by name
		bool isPicked(int _track, int _step) const;
		std::vector<int> pickedSteps(int _track) const;
		std::vector<int> linked() const;	// the selected tracks: by name and by their trigs
		bool isLinked(int _track) const;
		std::vector<int> targets(int _track) const;	// the tracks an edit on this one reaches
		std::vector<int> linkRows(int _track, int _param) const;	// of those, the ones whose parameter has its name
		// The trigs a lane edit on this one moves: the selected trigs whose parameter has its name, if it is selected.
		std::vector<Trig> lanePairs(int _track, int _step, int _param) const;
		const std::optional<Trig>& anchor() const { return m_anchor; }
		void clearSelection();
		// A click on a track's name picks the track alone, and a second one drops it; _add picks or drops it.
		void clickName(int _track, bool _add);
		// A click on a step: on a trig, picks it alone; _add picks or drops it; _range picks the rectangle from the
		// anchor. On an empty step, clears the selection unless _add.
		void clickCell(int _track, int _step, bool _add, bool _range);
		// Sweeping a rectangle: picks _base plus every trig whose cell it touches; _keepTracks keeps the named tracks.
		void sweep(const Band& _band, const std::vector<Trig>& _base, bool _keepTracks);
		void endSweep();	// the cursor goes to the selection's top left
		const std::optional<Band>& band() const { return m_band; }

		// What each track shows. Opening a track that shows nothing yet gives it its locked parameters as lanes and its
		// machine's own (synthesis) page.
		const TrackView& trackView(int _track) const;
		void setTrackView(int _track, TrackView _view);
		TrackView defaults(int _track) const;
		// Opens or closes the track and those selected with it; _all, every track. Track -1 opens every track unless
		// all are open, and then closes them.
		void toggleTrack(int _track, bool _all);
		bool allOpen() const;
		std::string saveTracks() const;
		void loadTracks(const std::string& _text);
		uint32_t tracksRevision() const { return m_tracksRevision; }	// changes whenever what a track shows does

		// Pages: each group's toggle, in the sliders' column by a track's row, shows or hides its page on the track and
		// those selected with it; track -1's, in the ruler's row, on every track. A page shown on a closed track opens
		// it, with that page alone.
		bool showsPage(int _track, int _group) const;	// open, with the page; -1: every track with the group
		bool showsPageSomewhere(int _group) const;
		void togglePage(int _track, int _group);
		static std::string pageLetter(const std::string& _groupName);	// S for Synth, 1 for LFO 1

		// The menu that chooses the lanes a track and those selected with it show; for track -1, every track.
		void openMenu(int _track, float _bottom, bool _right);
		void closeMenu() { m_menu.reset(); }
		bool menuOpen() const { return m_menu.has_value(); }
		int menuTrack() const { return m_menu ? m_menu->track : -1; }
		bool menuRight() const { return m_menu && m_menu->right; }	// opened from the sliders icon
		std::vector<int> menuTracks() const;
		std::string menuTitle() const;
		Rect menuRect() const;
		std::vector<MenuColumn> menuColumns() const;
		bool menuShows(int _param) const;	// every menu track with the parameter shows it as a lane
		bool menuLit(int _track) const;	// the menu chooses for this track
		// The menu's toggles, on the menu's tracks: a parameter's lane.
		void chooseParam(int _param);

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
		struct Restore
		{
			std::vector<md::RamEdit> edits;	// in order
			std::vector<KitSet> kits;
		};
		void recordEdit(const md::RamEdit& _edit);	// as it is sent
		void recordKit(int _track, int _param, int _value);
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
		// pasted, whole beats at a time, so pasting again carries on. What lands joins the selection once the machine
		// has it. A paste or move that needs more lock rows than the machine has is refused whole: nullopt.
		bool copySelection();
		bool hasClipboard() const { return !m_clipboard.empty(); }
		const std::optional<Trig>& cursor() const { return m_cursor; }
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
		std::vector<Trig> sliderUnlocks(int _track, int _param) const;

		// Geometry.
		// The sliders' column, on the right: the page toggles, the pages four sliders across, and the scroll bar.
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
		int pageColumns() const;	// the toggles' columns, in two rows
		float pageGridWidth() const;
		Rect pageToggleRect(int _track, int _group) const;	// -1: in the ruler's row
		// The notes lane: the notes from noteLow() at its bottom to noteHigh() at its top, one g_semitone each.
		float notesTop(int _track) const { return marksTop(_track) + marksHeight(_track); }
		// Marks: under an open track's row, a row of steps for each Mark the machine has: on the MD accent, slide and
		// swing, on the MM amp, filter, LFO, slide and swing. On the MD each plays from the track's own steps, or with
		// its switch on from the pattern's, the same for every track. They show with the toggle after the page
		// toggles, kept as a page past the last group.
		int marksGroup() const { return static_cast<int>(groups().size()); }
		bool hasGroup(int _track, int _group) const { return _group == marksGroup() || !slots(_track, _group).empty(); }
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
		std::vector<MenuColumn> menuLayout(Rect& _rect) const;
		Hit patternsBarHit(float _x, float _y) const;
		Hit patternsHit(float _x, float _y) const;
		void relayout();
		void choose(std::vector<uint8_t> TrackView::*_list, int _item, bool _add, const std::function<bool(int)>& _has);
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
		struct Change
		{
			int pattern = -1;
			std::vector<StepChange> steps;
			std::vector<KitChange> kits;
		};
		static constexpr size_t g_undoDepth = 100;
		Restore restore(const Change& _change, bool _undo) const;
		uint64_t mmBits(int _track, md::RamMmTrig _block) const;	// MM: a trig block of the pattern shown
		struct Placed
		{
			int track = 0;
			int step = 0;
			StepState state;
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
		int m_cued = -1;
		bool m_patternsOpen = false;
		int m_machinesTrack = -1;
		std::vector<MachineCell> machineLayout(Rect& _rect, std::vector<MachineHeading>* _headings = nullptr) const;
		Hit machinesHit(float _x, float _y) const;

		std::vector<Trig> m_picked;	// sorted
		std::vector<int> m_pickedTracks;	// sorted
		std::optional<Trig> m_anchor;
		std::optional<Band> m_band;

		std::array<TrackView, 16> m_trackViews{};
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
