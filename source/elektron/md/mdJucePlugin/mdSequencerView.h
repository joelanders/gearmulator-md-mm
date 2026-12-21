#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "mdSequencerModel.h"

#include "mdLib/mdpanel.h"

namespace juce
{
	class Colour;
	class Graphics;
	class Image;
}

namespace Rml
{
	class Element;
	class Event;
}

namespace juceRmlUi
{
	class ElemCanvas;
}

namespace mdJucePlugin
{
	// The pattern board. The editor adds it to any skin's document, over the hardware panel and the same size, so
	// switching between the two keeps the window as it is. It reads the pattern it shows through
	// md::RamBridge and sends lock, trig and length edits back through its queue, so they land between machine slices
	// on the audio thread. Kit values go through the plugin's parameters instead, as a knob turned on the machine
	// would, so the host's automation follows them, and the pattern the machine plays is chosen with its SET STATUS
	// message.
	class SequencerView
	{
		friend struct SequencerViewTestAccess;

	public:
		// A panel key held down (_down true) or let go; the board's play button stands for Play and Stop.
		using Press = std::function<void(md::PanelControl, bool _down)>;
		using Close = std::function<void()>;
		using Open = std::function<void()>;	// from the panel's button to the board
		// A track's kit value for a lock parameter number.
		using SetKit = std::function<void(int _track, int _param, int _value)>;
		// Mutes or unmutes a track on the machine; false if it cannot yet.
		using SetMute = std::function<bool(int _track, bool _muted)>;
		// Makes the machine play a pattern.
		using SelectPattern = std::function<void(int _pattern)>;
		// Sets the machine's tempo, bpm x 24.
		using SetTempo = std::function<void(int _bpmTimes24)>;
		// Puts a machine (its kit id) on a track.
		using AssignMachine = std::function<void(int _track, int _machine)>;

		SequencerView(md::MachineModel _model, Rml::Element& _body, Press _press, Close _close, Open _open,
			SetKit _setKit, SetMute _setMute);
		~SequencerView();

		void setSelectPattern(SelectPattern _select) { m_selectPattern = std::move(_select); }
		void setSetTempo(SetTempo _set) { m_setTempo = std::move(_set); }
		void setAssignMachine(AssignMachine _assign) { m_assignMachine = std::move(_assign); }

		bool isOpen() const { return m_open; }
		void setOpen(bool _open);

		// Presentation timer: the bridge, re-read under the device lock each tick, may be null. While the board is
		// closed it only shows the panel's button to it, once the bridge runs.
		void tick(const std::shared_ptr<md::RamBridge>& _bridge, double _nowMilliseconds);

		// Which tracks are open and what each shows, for the plugin's state.
		std::string saveTracks() const { return m_model.saveTracks(); }
		void loadTracks(const std::string& _text);
		uint32_t tracksRevision() const { return m_model.tracksRevision(); }

	private:
		void paint(const juce::Image& _image, juce::Graphics& _g);
		void paintTopBar(juce::Graphics& _g) const;
		void paintRuler(juce::Graphics& _g) const;
		void paintRows(juce::Graphics& _g) const;
		void paintPageToggles(juce::Graphics& _g, int _track) const;	// -1: the ruler's, for every track
		void paintLanes(juce::Graphics& _g) const;
		void paintMarks(juce::Graphics& _g) const;
		void paintMachines(juce::Graphics& _g) const;
		void paintValueBoxes(juce::Graphics& _g) const;
		void markTo(int _step);	// a drag across a mark's row sets each step it passes as the first
		void paintNotes(juce::Graphics& _g) const;
		void paintSliders(juce::Graphics& _g) const;
		void paintSlider(juce::Graphics& _g, const SequencerModel::Rect& _r, int _track, int _param, bool _hot) const;
		void paintOpenButton(juce::Graphics& _g) const;
		void showOpenButton(bool _show);
		void paintMenu(juce::Graphics& _g) const;
		void onKeyDown(Rml::Event& _event);
		void applyRestore(const SequencerModel::Restore& _restore);
		void send(const md::RamEdit& _edit);	// as submit, but kept out of undo
		// Edits that make one step to undo; nullopt, refused for want of lock rows, flashes the lock count.
		void submitAll(const std::optional<std::vector<md::RamEdit>>& _edits);
		void paintPatternsBar(juce::Graphics& _g) const;
		void paintPatterns(juce::Graphics& _g) const;
		juce::Colour launchColour(int _pattern) const;
		bool tickPatterns(double _nowMilliseconds);
		void launch(int _pattern);
		bool pointerToBoard(const Rml::Event& _event, float& _x, float& _y) const;
		void onMouseDown(Rml::Event& _event);
		void onDrag(Rml::Event& _event);
		void onMouseUp(bool _commit);
		void onDoubleClick(Rml::Event& _event);
		void onMouseMove(const Rml::Event& _event);
		void onScroll(Rml::Event& _event);
		void setHover(const SequencerModel::Hit& _hit);
		void beginEdit(int _param, std::vector<SequencerModel::PlanRow> _plan);
		void applyEdit(int _delta);
		void submit(const md::RamEdit& _edit);
		void repaint();

		enum class Gesture
		{
			None,
			Transport,	// the play button is held
			Sweep,		// on a step: a click, or a drag that sweeps a rectangle of trigs
			Lane,		// a lock lane: the trigs it moves follow the pointer
			Slider,		// a slider: the selected trigs' locks on each track it reaches, or the kit's value
			Note,		// a note: the selected notes follow the pointer, a semitone at a time
			Move,		// a selected trig: a click, or a drag that moves the selection (alt: copies it)
			Length,		// the pattern's length: up or down, a step at a time
			Mark,		// a mark's row: each step passed takes the first one's new state
			Value		// swing, accent or the tempo: up or down
		};

		Rml::Element& m_body;
		SequencerModel m_model;
		Press m_press;
		Close m_close;
		Open m_openBoard;
		SetKit m_setKit;
		SetMute m_setMute;
		SelectPattern m_selectPattern;
		SetTempo m_setTempo;
		AssignMachine m_assignMachine;
		SequencerModel::HitKind m_valueKind = SequencerModel::HitKind::None;	// Gesture::Value: swing, accent or tempo
		int m_valueStart = 0;
		int m_valueSent = 0;
		Rml::Element* m_board = nullptr;
		juceRmlUi::ElemCanvas* m_canvas = nullptr;
		Rml::Element* m_openButton = nullptr;	// on the panel
		juceRmlUi::ElemCanvas* m_openCanvas = nullptr;
		bool m_openShown = false;
		bool m_openHot = false;
		std::weak_ptr<md::RamBridge> m_bridge;
		md::RamPatternView m_latest;
		bool m_open = false;
		uint32_t m_lastBlock = 0;
		uint8_t m_lastClock = 0;
		double m_lastClockChange = -1e9;

		Gesture m_gesture = Gesture::None;
		int m_markTrack = -1;
		SequencerModel::Mark m_markFlag = SequencerModel::Mark::Accent;
		bool m_markOn = false;
		int m_markLast = -1;
		uint64_t m_markSent = 0;	// the steps this drag has set
		md::PanelControl m_transport = md::PanelControl::Play;
		float m_downX = 0;
		float m_downY = 0;
		bool m_moved = false;
		SequencerModel::Hit m_downHit;
		bool m_downAdd = false;
		bool m_downRange = false;
		std::vector<SequencerModel::Trig> m_sweepBase;
		int m_editParam = -1;
		std::vector<SequencerModel::PlanRow> m_plan;
		std::vector<std::vector<int>> m_sent;	// per plan row: the last value sent per step, or the kit's
		struct NoteMove
		{
			SequencerModel::Trig trig;
			int start = 0;
			int sent = 0;
		};
		std::vector<NoteMove> m_noteMoves;
		SequencerModel::MovePreview m_move;
		double m_lockFlashUntil = 0;	// a paste or move refused for want of lock rows: the count shows red till then
		bool m_lockFlash = false;
		bool m_clickOnUp = false;	// a note already selected: a click without a drag picks it alone
		int m_lengthStart = 0;
		int m_lengthSent = 0;
		double m_now = 0;
		double m_cuedAt = 0;
		bool m_blink = false;	// a cued pattern's triangle, lit or not
		int m_commandedMutes = -1;	// the mutes last sent to the machine, or what it has when none are on the way
		double m_mutesSentAt = 0;
	};
}
