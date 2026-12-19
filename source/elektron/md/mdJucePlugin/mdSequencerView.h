#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "mdSequencerModel.h"

#include "mdLib/mdpanel.h"

namespace juce
{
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
	// switching between the two keeps the window as it is. It reads the pattern being played through md::RamBridge
	// and sends edits back through its queue, so they land between machine slices on the audio thread.
	class SequencerView
	{
		friend struct SequencerViewTestAccess;

	public:
		// A panel key held down (_down true) or let go; the board's play button stands for Play and Stop.
		using Press = std::function<void(md::PanelControl, bool _down)>;
		using Close = std::function<void()>;

		SequencerView(md::MachineModel _model, Rml::Element& _body, Press _press, Close _close);
		~SequencerView();

		bool isOpen() const { return m_open; }
		void setOpen(bool _open);

		// Presentation timer: the bridge, re-read under the device lock each tick, may be null.
		void tick(const std::shared_ptr<md::RamBridge>& _bridge, double _nowMilliseconds);

	private:
		void paint(const juce::Image& _image, juce::Graphics& _g);
		void paintTopBar(juce::Graphics& _g) const;
		void paintTimeline(juce::Graphics& _g) const;
		void paintModule(juce::Graphics& _g) const;
		bool pointerToBoard(const Rml::Event& _event, float& _x, float& _y) const;
		void onMouseDown(Rml::Event& _event);
		void onDrag(Rml::Event& _event);
		void onMouseUp();
		void onDoubleClick(Rml::Event& _event);
		void onMouseMove(const Rml::Event& _event);
		void setHover(int _lane, int _step);
		void beginEdit(int _param, float _y);
		void applyEdit(int _delta);
		void submit(const md::RamEdit& _edit);
		void repaint();

		enum class Gesture
		{
			None,
			Transport,	// the play button is held
			Sweep,		// a band over a track picks trigs
			Lane,		// a lock lane: the trig taken hold of moves with the pointer, and the other selected ones as much
			Number		// a module value: the selected trigs move by the drag
		};

		Rml::Element& m_body;
		SequencerModel m_model;
		Press m_press;
		Close m_close;
		Rml::Element* m_board = nullptr;
		juceRmlUi::ElemCanvas* m_canvas = nullptr;
		std::weak_ptr<md::RamBridge> m_bridge;
		md::RamPatternView m_latest;
		bool m_open = false;
		uint32_t m_lastBlock = 0;
		uint8_t m_lastClock = 0;
		double m_lastClockChange = -1e9;

		Gesture m_gesture = Gesture::None;
		md::PanelControl m_transport = md::PanelControl::Play;
		float m_downX = 0;
		float m_downY = 0;
		bool m_moved = false;
		int m_sweepTrack = -1;
		float m_sweepFrom = 0;
		std::vector<int> m_sweepKeep;
		int m_sweepAnchor = -1;
		int m_editParam = -1;
		int m_editLane = -1;
		int m_editOrigin = 0;	// Lane: the lane's value at the pointer when the drag began
		int m_hoverLane = -1;	// the lane segment under the pointer, or being dragged
		int m_hoverStep = -1;
		std::vector<int> m_editSteps;
		std::vector<int> m_editStart;
		std::vector<int> m_editSent;
	};
}
