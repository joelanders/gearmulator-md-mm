#include "mdSequencerView.h"

#include "juceRmlUi/rmlElemCanvas.h"
#include "juceRmlUi/rmlEventListener.h"
#include "juceRmlUi/rmlHelper.h"
#include "RmlUi/Core/Context.h"
#include "RmlUi/Core/Element.h"
#include "RmlUi/Core/ElementDocument.h"

#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace mdJucePlugin
{
	namespace
	{
		using Model = SequencerModel;
		using HitKind = SequencerModel::HitKind;

		juce::Colour rgb(const uint32_t _rgb, const float _alpha = 1.0f)
		{
			return juce::Colour(0xff000000 | _rgb).withAlpha(_alpha);
		}

		juce::String utf8(const std::string& _s)
		{
			return juce::String::fromUTF8(_s.c_str());
		}

		juce::Rectangle<float> rect(const Model::Rect& _r)
		{
			return {_r.x, _r.y, _r.w, _r.h};
		}

		void text(juce::Graphics& _g, const std::string& _text, const juce::Rectangle<float> _area, const float _size,
			const juce::Colour _colour, const juce::Justification _just = juce::Justification::centredLeft,
			const bool _bold = false)
		{
			_g.setColour(_colour);
			_g.setFont(juce::Font(_size, _bold ? juce::Font::bold : juce::Font::plain));
			_g.drawText(utf8(_text), _area, _just, true);
		}

		enum class Align
		{
			Left,
			Centre,
			Right
		};

		// Text on a baseline, as the mockups place it.
		void textAt(juce::Graphics& _g, const std::string& _text, const float _x, const float _baseline, const float _size,
			const juce::Colour _colour, const Align _align = Align::Left)
		{
			const juce::Font font(_size);
			const auto s = utf8(_text);
			auto x = _x;
			if(_align != Align::Left)
			{
				const auto w = font.getStringWidthFloat(s);
				x -= _align == Align::Centre ? w / 2 : w;
			}
			juce::GlyphArrangement glyphs;
			glyphs.addLineOfText(font, s, x, _baseline);
			_g.setColour(_colour);
			glyphs.draw(_g);
		}

		void circle(juce::Graphics& _g, const float _x, const float _y, const float _r)
		{
			_g.fillEllipse(_x - _r, _y - _r, 2 * _r, 2 * _r);
		}

		void stroke(juce::Graphics& _g, const juce::Path& _path, const float _width)
		{
			_g.strokePath(_path, juce::PathStrokeType(_width, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
		}

		// A small arrow: pointing right when closed, down when open.
		void chevron(juce::Graphics& _g, const float _cx, const float _cy, const bool _open)
		{
			juce::Path p;
			if(_open)
			{
				p.startNewSubPath(_cx - 3.5f, _cy - 1.75f);
				p.lineTo(_cx, _cy + 1.75f);
				p.lineTo(_cx + 3.5f, _cy - 1.75f);
			}
			else
			{
				p.startNewSubPath(_cx - 1.75f, _cy - 3.5f);
				p.lineTo(_cx + 1.75f, _cy);
				p.lineTo(_cx - 1.75f, _cy + 3.5f);
			}
			stroke(_g, p, 1.5f);
		}

		// A track's fold, filled as Live's: pointing right when closed, down when open.
		void foldTriangle(juce::Graphics& _g, const float _cx, const float _cy, const bool _open)
		{
			juce::Path p;
			if(_open)
				p.addTriangle(_cx - 4.0f, _cy - 2.5f, _cx + 4.0f, _cy - 2.5f, _cx, _cy + 3.0f);
			else
				p.addTriangle(_cx - 2.5f, _cy - 4.0f, _cx - 2.5f, _cy + 4.0f, _cx + 3.0f, _cy);
			_g.fillPath(p);
		}

		// A launch triangle, pointing right, _h tall.
		void triangle(juce::Graphics& _g, const float _cx, const float _cy, const float _h)
		{
			juce::Path p;
			p.addTriangle(_cx - _h * 0.35f, _cy - _h / 2, _cx - _h * 0.35f, _cy + _h / 2, _cx + _h * 0.5f, _cy);
			_g.fillPath(p);
		}

		// The button that opens a track's choice of marks and lanes: two sliders.
		void sliders(juce::Graphics& _g, const float _cx, const float _cy)
		{
			juce::Path p;
			p.startNewSubPath(_cx - 5.0f, _cy - 2.5f);
			p.lineTo(_cx + 5.0f, _cy - 2.5f);
			p.startNewSubPath(_cx - 5.0f, _cy + 2.5f);
			p.lineTo(_cx + 5.0f, _cy + 2.5f);
			stroke(_g, p, 1.25f);
			circle(_g, _cx - 2.0f, _cy - 2.5f, 1.75f);
			circle(_g, _cx + 2.0f, _cy + 2.5f, 1.75f);
		}

		// Undo: an arrow back, its tail curling round below; redo is its mirror image.
		void undoIcon(juce::Graphics& _g, const float _cx, const float _cy, const bool _redo)
		{
			const auto x = [&](const float _dx) { return _redo ? _cx - _dx : _cx + _dx; };
			juce::Path p;
			p.startNewSubPath(x(-5.0f), _cy - 2.0f);
			p.lineTo(x(1.5f), _cy - 2.0f);
			p.quadraticTo(x(5.5f), _cy - 2.0f, x(5.5f), _cy + 1.5f);
			p.quadraticTo(x(5.5f), _cy + 5.0f, x(1.5f), _cy + 5.0f);
			p.lineTo(x(-1.0f), _cy + 5.0f);
			p.startNewSubPath(x(-2.0f), _cy - 5.0f);
			p.lineTo(x(-5.0f), _cy - 2.0f);
			p.lineTo(x(-2.0f), _cy + 1.0f);
			stroke(_g, p, 1.4f);
		}

		// The menu's icon, in a 12 dp square: a lane's step line.
		void laneIcon(juce::Graphics& _g, const float _x, const float _y)
		{
			juce::Path p;
			p.startNewSubPath(_x + 1.0f, _y + 8.5f);
			p.lineTo(_x + 4.5f, _y + 8.5f);
			p.lineTo(_x + 4.5f, _y + 4.0f);
			p.lineTo(_x + 8.0f, _y + 4.0f);
			p.lineTo(_x + 8.0f, _y + 6.5f);
			p.lineTo(_x + 11.0f, _y + 6.5f);
			_g.strokePath(p, juce::PathStrokeType(1.5f));
		}

		// The menu's icon for the marks, in a 12 dp square: their rows.
		void marksIcon(juce::Graphics& _g, const float _x, const float _y)
		{
			for(int k = 0; k < 3; ++k)
				_g.fillRect(_x + 0.5f, _y + 2.5f + 3.0f * static_cast<float>(k), 11.0f, 1.5f);
		}

		// The text typed into a field as tenths: digits, and at most one point with one digit after it counted.
		std::optional<int> tenthsOf(const std::string& _text)
		{
			int whole = 0;
			int tenth = 0;
			auto point = false;
			auto digits = false;
			auto after = 0;
			for(const auto c : _text)
			{
				if(c == '.')
				{
					if(point)
						return std::nullopt;
					point = true;
					continue;
				}
				if(c < '0' || c > '9')
					return std::nullopt;
				digits = true;
				if(!point)
					whole = whole * 10 + (c - '0');
				else if(after++ == 0)
					tenth = c - '0';
			}
			if(!digits)
				return std::nullopt;
			return whole * 10 + tenth;
		}

		// A size the skin gave the body, in dp: its own property where it is in dp, else its laid-out size.
		float bodyDp(Rml::Element& _body, const Rml::PropertyId _id)
		{
			if(const auto* p = _body.GetLocalProperty(_id); p && p->unit == Rml::Unit::DP)
				return p->Get<float>(_body.GetCoreInstance());
			const auto* context = _body.GetContext();
			const auto ratio = context ? context->GetDensityIndependentPixelRatio() : 1.0f;
			const auto size = _body.GetBox().GetSize(Rml::BoxArea::Content);
			return (_id == Rml::PropertyId::Width ? size.x : size.y) / std::max(ratio, 0.01f);
		}

		bool sameContent(const md::RamPatternView& _a, const md::RamPatternView& _b)
		{
			if(_a.pattern != _b.pattern || _a.length != _b.length || _a.trigs != _b.trigs || _a.notes != _b.notes
				|| _a.rowCount != _b.rowCount || _a.kit.name != _b.kit.name || _a.kit.machines != _b.kit.machines
				|| _a.kit.number != _b.kit.number || _a.kit.unsaved != _b.kit.unsaved
				|| _a.kit.lfos != _b.kit.lfos || _a.kit.effects != _b.kit.effects
				|| _a.kit.params != _b.kit.params || _a.mutes != _b.mutes || _a.flags != _b.flags
				|| _a.flagsAll != _b.flagsAll || _a.flagsAllOn != _b.flagsAllOn || _a.accentAmount != _b.accentAmount
				|| _a.swing != _b.swing || _a.tempoMultiplier != _b.tempoMultiplier || _a.scale != _b.scale
				|| _a.mmTrigs != _b.mmTrigs || _a.tempo != _b.tempo)
				return false;
			for(int r = 0; r < _a.rowCount; ++r)
			{
				const auto& x = _a.rows[static_cast<size_t>(r)];
				const auto& y = _b.rows[static_cast<size_t>(r)];
				if(x.track != y.track || x.param != y.param || x.values != y.values)
					return false;
			}
			return true;
		}

		// The firmware moves its clock byte only while playing; a step is at most half a second at 30 BPM.
		constexpr double g_playingTimeoutMilliseconds = 700.0;
		// After Stop the clock may move once more before the machine takes it; moving on past this, it did not stop.
		constexpr double g_stopMilliseconds = 200.0;
		// RmlUi's wheel unit, in pixels.
		constexpr float g_wheelUnit = 80.0f;

		// The mockups' palette.
		constexpr uint32_t g_bar = 0x212429;
		constexpr uint32_t g_timeline = 0x111315;
		// Grounds: trig rows lightest, lanes a step darker under them, each in two shades that alternate every four steps;
		// a lane's ground runs on under its slider.
		constexpr uint32_t g_rowA = 0x282b31;
		constexpr uint32_t g_rowB = 0x222529;
		constexpr uint32_t g_laneA = 0x1e2024;
		constexpr uint32_t g_laneB = 0x18191d;
		constexpr uint32_t g_laneGround = 0x16171a;
		constexpr uint32_t g_column = 0x16181b;
		constexpr uint32_t g_edge = 0x0b0c0e;
		constexpr uint32_t g_laneEdge = 0x0f1012;	// between a track's row and its lanes, and between lanes
		constexpr uint32_t g_button = 0x2d3137;
		constexpr uint32_t g_well = 0x17191c;
		constexpr uint32_t g_wellEdge = 0x33373e;
		constexpr uint32_t g_wellEdgeHot = 0x4f5560;
		constexpr uint32_t g_tabOn = 0x34383f;
		constexpr uint32_t g_bright = 0xe4e7eb;
		constexpr uint32_t g_text = 0xd9dde2;
		constexpr uint32_t g_soft = 0xc3c9d1;
		constexpr uint32_t g_label = 0x9aa2ad;
		constexpr uint32_t g_caption = 0x848c97;
		constexpr uint32_t g_dim = 0x6b727c;
		constexpr uint32_t g_faint = 0x5b626c;
		constexpr uint32_t g_off = 0x4a5059;
		constexpr uint32_t g_grey = 0x8d949e;
		constexpr uint32_t g_full = 0xd9776e;
		constexpr uint32_t g_sliderWell = 0x25282d;
		constexpr uint32_t g_sliderWellHot = 0x2b2e34;
		constexpr uint32_t g_sliderFill = 0x3d424a;
		constexpr uint32_t g_white = 0xf1f3f5;
		constexpr uint32_t g_menu = 0x23262b;
		constexpr uint32_t g_menuEdge = 0x30343b;
		constexpr uint32_t g_menuHover = 0x2a2e34;
		constexpr uint32_t g_toggleOn = 0x3a3f47;
		constexpr uint32_t g_scrollTrack = 0x1f2226;
		constexpr uint32_t g_muteOn = 0xd0a23e;
		constexpr uint32_t g_soloOn = 0x5d9fd8;
		constexpr uint32_t g_onText = 0x16181b;
		constexpr uint32_t g_launchOn = 0x63c46e;	// the machine plays the pattern
		constexpr uint32_t g_patternCell = 0x1c1f23;
		// A cued pattern's triangle blinks at this, and while stopped the cue is dropped after the timeout: the
		// machine takes a pattern at once then.
		constexpr double g_blinkMilliseconds = 300.0;
		constexpr double g_cueTimeoutMilliseconds = 1500.0;
		// Machine time from the first view after mutes were sent: they have all arrived; and what is not taken by then
		// was refused, or changed on the machine's panel meanwhile.
		constexpr uint64_t g_mutesArriveSamples = md::g_samplerate / 4;
		constexpr uint64_t g_mutesRefusedSamples = md::g_samplerate;
		// Settings sent have reached the kit after so long, whatever the host's block size; what still differs is sent
		// again, a few times at most.
		constexpr double g_kitSettleMilliseconds = 120.0;
		constexpr double g_machineTimeoutMilliseconds = 1500.0;
		constexpr int g_kitRepairs = 5;
	}

	SequencerView::SequencerView(const md::MachineModel _model, Rml::Element& _body, Press _press, Close _close,
		Open _open, SetKit _setKit, SetMute _setMute)
		: m_body(_body)
		, m_model(_model, bodyDp(_body, Rml::PropertyId::Width), bodyDp(_body, Rml::PropertyId::Height))
		, m_press(std::move(_press))
		, m_close(std::move(_close))
		, m_openBoard(std::move(_open))
		, m_setKit(std::move(_setKit))
		, m_setMute(std::move(_setMute))
	{
		auto* doc = m_body.GetOwnerDocument();
		if(!doc)
			return;
		// Over the panel, at its size: the panel stays laid out underneath, so closing the board shows it as it was.
		auto board = doc->CreateElement("div");
		board->SetId("sequencerBoard");
		board->SetProperty(Rml::PropertyId::Position, Rml::Style::Position::Absolute);
		board->SetProperty(Rml::PropertyId::Left, Rml::Property(0.0f, Rml::Unit::DP));
		board->SetProperty(Rml::PropertyId::Top, Rml::Property(0.0f, Rml::Unit::DP));
		board->SetProperty(Rml::PropertyId::Width, Rml::Property(m_model.width(), Rml::Unit::DP));
		board->SetProperty(Rml::PropertyId::Height, Rml::Property(m_model.height(), Rml::Unit::DP));
		board->SetProperty(Rml::PropertyId::ZIndex, Rml::Property(100.0f, Rml::Unit::NUMBER));
		board->SetProperty(Rml::PropertyId::BackgroundColor, Rml::Property(Rml::Colourb(0x14, 0x16, 0x19),
			Rml::Unit::COLOUR));
		board->SetProperty(Rml::PropertyId::Display, Rml::Style::Display::None);
		m_board = m_body.AppendChild(std::move(board));

		m_canvas = juceRmlUi::ElemCanvas::create(m_board);
		m_canvas->setClearEveryFrame(true);
		m_canvas->setPixelAligned(true);
		// RmlUi sends Drag events only to an element marked draggable.
		m_canvas->SetProperty(Rml::PropertyId::Drag, Rml::Style::Drag::Drag);
		m_canvas->setRepaintGraphicsCallback([this](const juce::Image& _image, juce::Graphics& _g)
		{
			paint(_image, _g);
		});
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mousedown, [this](Rml::Event& _e) { onMouseDown(_e); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Drag, [this](Rml::Event& _e) { onDrag(_e); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Dragend, [this](Rml::Event&) { onMouseUp(true); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mouseup, [this](Rml::Event&) { onMouseUp(true); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Dblclick, [this](Rml::Event& _e) { onDoubleClick(_e); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mousemove, [this](Rml::Event& _e) { onMouseMove(_e); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mousescroll, [this](Rml::Event& _e) { onScroll(_e); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mouseout, [this](Rml::Event&)
		{
			if(m_gesture == Gesture::None)
				setHover({});
		});
		// Undo and redo keys reach the document, as nothing on the board takes the focus.
		juceRmlUi::EventListener::Add(doc, Rml::EventId::Keydown, [this](Rml::Event& _e) { onKeyDown(_e); });

		// The way back from the panel: a button in the strip of port names along its top, between MIDI THRU and DC
		// IN, drawn as the board's own buttons are.
		const auto md = _model == md::MachineModel::Machinedrum;
		auto button = doc->CreateElement("div");
		button->SetId("sequencerBoardButton");
		button->SetProperty(Rml::PropertyId::Position, Rml::Style::Position::Absolute);
		button->SetProperty(Rml::PropertyId::Left, Rml::Property(md ? 871.0f : 843.0f, Rml::Unit::DP));
		button->SetProperty(Rml::PropertyId::Top, Rml::Property(7.0f, Rml::Unit::DP));
		button->SetProperty(Rml::PropertyId::Width, Rml::Property(60.0f, Rml::Unit::DP));
		button->SetProperty(Rml::PropertyId::Height, Rml::Property(22.0f, Rml::Unit::DP));
		button->SetProperty(Rml::PropertyId::ZIndex, Rml::Property(99.0f, Rml::Unit::NUMBER));
		button->SetProperty(Rml::PropertyId::Display, Rml::Style::Display::None);
		m_openButton = m_body.AppendChild(std::move(button));
		m_openCanvas = juceRmlUi::ElemCanvas::create(m_openButton);
		m_openCanvas->setClearEveryFrame(true);
		m_openCanvas->setRepaintGraphicsCallback([this](const juce::Image&, juce::Graphics& _g)
		{
			paintOpenButton(_g);
		});
		juceRmlUi::EventListener::Add(m_openCanvas, Rml::EventId::Mousedown, [this](Rml::Event& _e)
		{
			if(juceRmlUi::helper::getMouseButton(_e) != juceRmlUi::MouseButton::Left
				|| juceRmlUi::helper::isContextMenu(_e))
				return;
			_e.StopPropagation();
			m_openHot = false;
			if(m_openBoard)
				m_openBoard();
		});
		const auto hot = [this](const bool _hot)
		{
			m_openHot = _hot;
			m_openCanvas->repaint();
		};
		juceRmlUi::EventListener::Add(m_openCanvas, Rml::EventId::Mouseover, [hot](Rml::Event&) { hot(true); });
		juceRmlUi::EventListener::Add(m_openCanvas, Rml::EventId::Mouseout, [hot](Rml::Event&) { hot(false); });
	}

	SequencerView::~SequencerView()
	{
		// Nobody changes a sound by hand without the window, so nothing is saved by itself then either: the host's
		// automation would be all there is to save.
		if(const auto bridge = m_bridge.lock())
		{
			bridge->watchPattern(md::RamBridge::g_watchNone);
			bridge->setAutoSaveKit(false);
		}
	}

	void SequencerView::setOpen(const bool _open)
	{
		if(!_open)
		{
			onMouseUp(false);
			m_typing.reset();
			if(m_machineCheck)
				m_machineCheck->restored.undone = false;
			m_model.closeMenu();
			m_model.closePatterns();
			m_model.closeSpeeds();
			m_model.closeMachines();
			m_model.closeColours();
		}
		m_open = _open;
		const auto bridge = m_bridge.lock();
		showOpenButton(!_open && bridge && bridge->isAvailable());
		if(m_board)
		{
			if(_open)
				m_board->RemoveProperty(Rml::PropertyId::Display);
			else
				m_board->SetProperty(Rml::PropertyId::Display, Rml::Style::Display::None);
		}
		if(const auto bridge = m_bridge.lock())
			bridge->watchPattern(_open ? m_model.watchedPattern() : md::RamBridge::g_watchNone);
		repaint();
	}

	void SequencerView::loadTracks(const std::string& _text)
	{
		onMouseUp(false);
		m_model.loadTracks(_text);
		repaint();
	}

	void SequencerView::tick(const std::shared_ptr<md::RamBridge>& _bridge, const double _nowMilliseconds)
	{
		m_bridge = _bridge;
		showOpenButton(!m_open && _bridge && _bridge->isAvailable());
		// With the board closed too, for the panel's knobs.
		if(_bridge)
			_bridge->setAutoSaveKit(m_model.autoSaveKit());
		if(!m_open || !_bridge)
			return;

		bool changed = false;
		const auto play = _bridge->latestPlay();
		const auto shown = m_model.shownPattern();
		m_model.setMachinePattern(play.pattern);
		changed |= m_model.shownPattern() != shown;
		changed |= tickPatterns(_nowMilliseconds);
		_bridge->watchPattern(m_model.watchedPattern());

		if(play.clock != m_lastClock)
		{
			m_lastClock = play.clock;
			if(_nowMilliseconds >= m_stopUntil)
			{
				m_lastClockChange = _nowMilliseconds;
				m_playAsked = false;
			}
		}
		// Asked to play, it counts as playing at once, and stops counting if the clock never moves. The playhead waits
		// for the clock.
		const bool playing = _nowMilliseconds - m_lastClockChange < g_playingTimeoutMilliseconds;
		const auto before = m_model.playStep();
		const auto wasPlaying = m_model.playing();
		m_model.setStep(m_playAsked ? -1 : play.step, playing);
		changed |= m_model.playStep() != before || playing != wasPlaying;

		// Only the pattern shown: just after another is chosen the bridge still has the last one.
		if(_bridge->latestPattern(m_latest) && m_latest.block != m_lastBlock && m_model.wants(m_latest))
		{
			m_lastBlock = m_latest.block;
			m_viewSamples = m_latest.samples;
			if(!sameContent(m_latest, m_model.view()))
			{
				m_model.setView(m_latest);
				changed = true;
			}
		}

		if(m_machineCheck)
			checkMachine(_nowMilliseconds);

		if(m_model.hasView())
			changed |= tickMutes();
		if(m_lockFlash && juce::Time::getMillisecondCounterHiRes() >= m_lockFlashUntil)
		{
			m_lockFlash = false;
			changed = true;
		}
		if(changed)
			repaint();
	}

	bool SequencerView::tickMutes()
	{
		// Mutes and solos reach the machine as its own mutes. Those on the way show one after the other, so what it has
		// says nothing until it has run for a while since the last was sent; what it has not taken by then, it keeps.
		const auto machine = m_model.view().mutes;
		if(!m_model.mutesPending())
		{
			m_commandedMutes = machine;
			return false;
		}
		const auto wanted = m_model.wantedMutes();
		if(m_commandedMutes < 0)
			m_commandedMutes = machine;
		if(wanted != m_commandedMutes)
		{
			bool sent = true;
			for(int t = 0; t < m_model.tracks(); ++t)
				if((wanted ^ m_commandedMutes) >> t & 1)
					sent = m_setMute && m_setMute(t, (wanted >> t & 1) != 0) && sent;
			m_commandedMutes = wanted;
			m_mutesSentBlock = m_lastBlock;
			m_mutesSince.reset();
			if(sent)
				return false;
		}
		else
		{
			// Counted from the first view after they were sent: the one before may be old, if the board was closed.
			if(!m_mutesSince && m_lastBlock != m_mutesSentBlock)
				m_mutesSince = m_viewSamples;
			if(!m_mutesSince)
				return false;
			const auto ran = m_viewSamples - *m_mutesSince;
			if(ran < (machine == wanted ? g_mutesArriveSamples : g_mutesRefusedSamples))
				return false;
		}
		m_model.settleMutes();
		return true;
	}

	void SequencerView::repaint()
	{
		if(m_canvas && m_open)
			m_canvas->repaint();
	}

	void SequencerView::paint(const juce::Image&, juce::Graphics& _g)
	{
		const auto size = m_canvas->GetBox().GetSize(Rml::BoxArea::Content);
		if(size.x <= 0 || m_model.width() <= 0)
			return;

		const auto& m = m_model;
		juce::Graphics::ScopedSaveState state(_g);
		_g.addTransform(juce::AffineTransform::scale(size.x / m.width()));
		const auto tw = m.timelineWidth();
		_g.setColour(rgb(g_timeline));
		_g.fillRect(0.0f, Model::g_topBar, tw, m.height() - Model::g_topBar);
		_g.setColour(rgb(g_column));
		_g.fillRect(tw, Model::g_topBar, m.width() - tw, m.height() - Model::g_topBar);
		_g.setColour(rgb(g_edge));
		_g.fillRect(tw, Model::g_topBar, 1.0f, m.height() - Model::g_topBar);
		paintTopBar(_g);
		if(!m.hasView())
		{
			text(_g, "Waiting for the machine", {Model::g_gutter, m.rowsTop(), 300, 20}, 13.0f, rgb(g_dim));
			return;
		}
		paintRuler(_g);
		{
			juce::Graphics::ScopedSaveState clip(_g);
			_g.reduceClipRegion(juce::Rectangle<float>(0.0f, m.rowsTop(), m.width(), m.height() - m.rowsTop())
				.getSmallestIntegerContainer());
			paintRows(_g);
			paintLanes(_g);
			paintMarks(_g);
			paintNotes(_g);
			paintSliders(_g);
		}

		// A rectangle being swept, and the scroll bar once open tracks outgrow the board.
		if(const auto& band = m.band())
		{
			const auto r = juce::Rectangle<float>::leftTopRightBottom(std::min(band->x0, band->x1),
				std::min(band->y0, band->y1), std::max(band->x0, band->x1), std::max(band->y0, band->y1));
			_g.setColour(rgb(g_soft, 0.08f));
			_g.fillRect(r);
			_g.setColour(rgb(g_soft, 0.6f));
			_g.drawRect(r, 1.0f);
		}
		if(const auto track = m.scrollTrack(); !track.empty())
		{
			_g.setColour(rgb(g_scrollTrack));
			_g.fillRoundedRectangle(rect(track), 1.5f);
			_g.setColour(rgb(g_off));
			_g.fillRoundedRectangle(rect(m.scrollThumb()), 1.5f);
		}
		paintMenu(_g);
		paintPatterns(_g);
		paintSpeeds(_g);
		paintMachines(_g);
		paintColours(_g);
	}

	void SequencerView::paintTopBar(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		const auto w = m.width();
		_g.setColour(rgb(g_bar));
		_g.fillRect(0.0f, 0.0f, w, Model::g_topBar);
		_g.setColour(juce::Colours::white.withAlpha(0.07f));
		_g.fillRect(0.0f, 0.0f, w, 1.0f);
		_g.setColour(rgb(g_edge));
		_g.fillRect(0.0f, Model::g_topBar - 1.0f, w, 1.0f);

		const auto mm = m.model() == md::MachineModel::Monomachine;
		text(_g, mm ? "Monomachine" : "Machinedrum", {16, 0, 112, Model::g_topBar}, 13.0f, rgb(g_bright),
			juce::Justification::centredLeft, true);

		// Play, or stop while playing.
		const auto play = rect(m.playButton());
		_g.setColour(rgb(g_button));
		_g.fillRoundedRectangle(play, 4.0f);
		_g.setColour(rgb(g_bright));
		const auto c = play.getCentre();
		if(m.playing())
			_g.fillRect(c.x - 4.5f, c.y - 4.5f, 9.0f, 9.0f);
		else
		{
			juce::Path triangle;
			triangle.addTriangle(c.x - 3.5f, c.y - 5.0f, c.x - 3.5f, c.y + 5.0f, c.x + 5.0f, c.y);
			_g.fillPath(triangle);
		}

		paintPatternsBar(_g);
		paintValueBoxes(_g);

		const auto panel = rect(m.panelButton());
		_g.setColour(rgb(g_button));
		_g.fillRoundedRectangle(panel, 4.0f);
		text(_g, "Panel", panel, 13.0f, rgb(g_bright), juce::Justification::centred);

		// Undo and redo, dimmed with nothing to take back or do again.
		const auto& hover = m.hover();
		const auto historyButton = [&](const Model::Rect& _r, const bool _enabled, const bool _hot, const bool _redo)
		{
			const auto r = rect(_r);
			_g.setColour(rgb(g_button));
			_g.fillRoundedRectangle(r, 4.0f);
			_g.setColour(rgb(!_enabled ? g_off : _hot ? g_white : g_bright));
			undoIcon(_g, r.getCentreX(), r.getCentreY() - 1.5f, _redo);
		};
		historyButton(m.undoButton(), m.canUndo(), hover.kind == HitKind::UndoButton, false);
		historyButton(m.redoButton(), m.canRedo(), hover.kind == HitKind::RedoButton, true);

		// The kit, one button in two: saves it, dimmed with nothing to save, and the switch that has it saved by itself.
		const auto save = rect(m.saveKitButton());
		const auto side = rect(m.autoSaveButton());
		_g.setColour(rgb(g_button));
		_g.fillRoundedRectangle(save.getUnion(side), 4.0f);
		if(m.autoSaveKit())
		{
			juce::Path p;
			p.addRoundedRectangle(side.getX(), side.getY(), side.getWidth(), side.getHeight(), 4.0f, 4.0f, false, true,
				false, true);
			_g.setColour(rgb(g_tabOn));
			_g.fillPath(p);
		}
		_g.setColour(rgb(g_bar));
		_g.fillRect(save.getRight(), save.getY(), side.getX() - save.getRight(), save.getHeight());
		text(_g, "Save kit", save, 13.0f, rgb(!m.kitUnsaved() ? g_off : hover.kind == HitKind::SaveKit ? g_white : g_bright),
			juce::Justification::centred);
		text(_g, "Auto", side, 13.0f, rgb(m.autoSaveKit() || hover.kind == HitKind::AutoSave ? g_bright : g_label),
			juce::Justification::centred);

		// The lock budget, after the values.
		if(m.hasView())
		{
			const auto used = m.lockCount();
			const auto limit = m.lockLimit();
			textAt(_g, std::to_string(used) + " of " + std::to_string(limit) + " locks", m.locksX(),
				Model::g_topBar / 2 + 4.0f, 11.5f,
				rgb(used >= limit || m_lockFlash ? g_full : used > limit - 8 ? g_bright : g_dim));
		}
	}

	void SequencerView::paintRuler(juce::Graphics& _g) const
	{
		// The row for every track: its triangle opens or closes them all, its sliders icon opens the menu for all. Then
		// step numbers.
		const auto& m = m_model;
		const auto& hover = m.hover();
		const auto baseline = Model::g_topBar + 18.7f;
		const auto cy = Model::g_topBar + Model::g_ruler / 2;
		const auto hot = [&](const HitKind _kind) { return hover.kind == _kind && hover.track < 0; };
		_g.setColour(rgb(hot(HitKind::Fold) ? g_bright : g_label));
		foldTriangle(_g, 8.0f, cy, m.allOpen());
		// The kit, over the tracks' machines.
		if(m.hasView())
		{
			// A long one gets smaller, then narrower, short of the step numbers.
			const auto kit = utf8(m.kitName());
			const auto room = Model::g_gutter - 6.0f - 24.0f;
			auto size = 11.5f;
			while(size > 9.0f && juce::Font(size).getStringWidthFloat(kit) > room)
				size -= 0.5f;
			_g.setColour(rgb(0xaab1bb));
			_g.setFont(juce::Font(size));
			_g.drawFittedText(kit, juce::Rectangle<float>(24.0f, Model::g_topBar, room, Model::g_ruler).toNearestInt(),
				juce::Justification::centredLeft, 1, 0.7f);
		}
		const auto allMenu = m.menuOpen() && m.menuTrack() < 0;
		textAt(_g, "All", m.choiceX() - 10.0f, baseline, 10.5f, rgb(hot(HitKind::Choice) || allMenu ? g_bright : g_label),
			Align::Right);
		_g.setColour(rgb(hot(HitKind::Choice) || allMenu ? g_bright : g_dim));
		sliders(_g, m.choiceX(), cy);

		// Over the pages' column, a tab per page: the lit ones show on every open track.
		const auto groups = m.groups();
		for(int g = 0; g < static_cast<int>(groups.size()); ++g)
		{
			const auto r = rect(m.pageTab(g));
			const auto on = m.showsPage(g);
			const auto tabHot = hover.kind == HitKind::PageTab && hover.group == g;
			if(on || tabHot)
			{
				_g.setColour(rgb(on ? g_tabOn : g_button));
				_g.fillRoundedRectangle(r, 3.0f);
			}
			textAt(_g, groups[static_cast<size_t>(g)].name, r.getCentreX(), r.getCentreY() + 4.0f, 11.5f,
				rgb(on || tabHot ? g_bright : g_label), Align::Centre);
		}

		const auto sw = m.stepWidth();
		const auto every = sw >= 16.0f ? 1 : sw >= 8.0f ? 2 : 4;
		for(int k = 0; k < m.steps(); ++k)
		{
			if(k % every != 0 && k % 4 != 0)
				continue;
			const auto colour = k == m.playStep() ? 0xffffff : k % 4 == 0 ? 0xaab1bb : g_faint;
			textAt(_g, std::to_string(k + 1), m.stepX(k) + sw / 2, baseline, 10.5f, rgb(colour), Align::Centre);
		}
	}

	void SequencerView::paintRows(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		const auto w = m.width();
		const auto steps = m.steps();
		const auto x0 = Model::g_gutter;
		const auto sw = m.stepWidth();
		const auto rh = m.rowHeight();
		const auto top = m.rowsTop() - m.scroll();
		const auto bottom = m.contentBottom();
		const auto playStep = m.playStep();
		const auto& hover = m.hover();
		const auto menuTracks = m.menuTracks();

		// Grounds: trig rows, and lanes a step darker, every four steps in the other shade, as bars are in Live; a lane's
		// ground runs the board's width, to its slider.
		const auto bands = [&](const float _y, const float _h, const uint32_t _even, const uint32_t _odd)
		{
			for(int k = 0; k < steps; k += 4)
			{
				const auto x = m.stepX(k);
				_g.setColour(rgb((k / 4) % 2 == 0 ? _even : _odd));
				_g.fillRect(x, _y, m.stepX(std::min(k + 4, steps)) - x, _h);
			}
		};
		for(const auto& item : m.items())
		{
			const auto y = item.y - m.scroll();
			if(y > m.height() || y + item.h < m.rowsTop())
				continue;
			if(item.param == -1)
			{
				bands(y, item.h, g_rowA, g_rowB);
				continue;
			}
			_g.setColour(rgb(g_laneGround));
			_g.fillRect(0.0f, y, m.timelineWidth(), item.h);
			bands(y, item.h, g_laneA, g_laneB);
		}
		// Every other track is a lighter grey across the board, so a track can be followed from its name to its sliders
		// when it has no trigs.
		_g.setColour(juce::Colours::white.withAlpha(0.045f));
		for(int t = 0; t < m.tracks(); t += 2)
			_g.fillRect(0.0f, m.rowTop(t), w, m.trackBottom(t) - m.rowTop(t));

		// Faint lines between steps, on rows and lanes, so each cell reads on its own (what is left under a track whose
		// pages outgrow its lanes stays bare); and a firm line between tracks.
		_g.setColour(juce::Colours::black.withAlpha(0.2f));
		for(const auto& item : m.items())
		{
			const auto y = item.y - m.scroll();
			if(y > m.height() || y + item.h < m.rowsTop())
				continue;
			for(int k = 1; k < steps; ++k)
				if(k % 4 != 0)
					_g.fillRect(m.stepX(k) - 0.5f, y, 1.0f, item.h);
		}
		// Each lane is edged above and below, across the board to its slider.
		_g.setColour(rgb(g_laneEdge));
		for(const auto& item : m.items())
		{
			const auto y = item.y - m.scroll();
			if(item.param == -1 || y > m.height() || y + item.h < m.rowsTop())
				continue;
			_g.fillRect(0.0f, y - 0.5f, m.timelineWidth(), 1.0f);
			_g.fillRect(0.0f, y + item.h - 0.5f, m.timelineWidth(), 1.0f);
		}
		_g.setColour(rgb(g_edge));
		for(int t = 0; t + 1 < m.tracks(); ++t)
			_g.fillRect(0.0f, m.trackBottom(t) - 0.5f, w, 1.0f);
		if(playStep >= 0 && playStep < steps)
		{
			_g.setColour(juce::Colours::white.withAlpha(0.05f));
			_g.fillRect(m.stepX(playStep), top, sw, bottom - top);
		}

		// Tracks: arrow, number, machine, trig cells in the track's colour, and the choice's sliders.
		for(int t = 0; t < m.tracks(); ++t)
		{
			const auto yt = m.rowTop(t);
			if(yt > m.height() || m.trackBottom(t) < m.rowsTop())
				continue;
			const auto cy = yt + rh / 2;
			const auto colour = rgb(m.trackColour(t));
			const auto open = m.trackView(t).open;
			const auto mine = hover.track == t && hover.kind != HitKind::MenuInside && hover.kind != HitKind::MenuToggle;
			const auto nameHot = mine && (hover.kind == HitKind::Name || hover.kind == HitKind::Cell);
			const auto rowHot = mine && (nameHot || hover.kind == HitKind::Fold || hover.kind == HitKind::Choice);
			const auto choiceHot = (mine && hover.kind == HitKind::Choice)
				|| std::find(menuTracks.begin(), menuTracks.end(), t) != menuTracks.end();

			const auto silent = m.silent(t);
			_g.setColour(rgb(mine && hover.kind == HitKind::Fold ? g_bright : g_label));
			foldTriangle(_g, 8.0f, cy, open);

			// Mute and solo, as on a track in Live.
			const auto button = [&](const Model::Rect& _r, const char* _label, const bool _on, const uint32_t _onColour,
				const bool _hot)
			{
				const auto r = rect(_r);
				_g.setColour(rgb(_on ? _onColour : g_button, _on && _hot ? 0.85f : 1.0f));
				_g.fillRoundedRectangle(r, 3.0f);
				textAt(_g, _label, r.getCentreX(), r.getCentreY() + 3.6f, 10.0f,
					rgb(_on ? g_onText : _hot ? g_bright : g_dim), Align::Centre);
			};
			button(m.muteRect(t), "M", m.muted(t), g_muteOn, mine && hover.kind == HitKind::Mute);
			button(m.soloRect(t), "S", m.soloed(t), g_soloOn, mine && hover.kind == HitKind::Solo);

			if(open || rowHot || choiceHot)
			{
				_g.setColour(rgb(choiceHot ? g_bright : g_dim));
				sliders(_g, m.choiceX(), cy);
			}
			textAt(_g, std::to_string(t + 1), 18.5f, cy + 3.6f, 10.0f, rgb(g_dim), Align::Centre);
			// The name is a button, filled in the track's colour as a track's title is in Live: the machines open from it,
			// and its colours from a right-click. A silent track's name and trigs are dimmed.
			const auto b = rect(m.machineButton(t));
			const auto buttonHot = (mine && hover.kind == HitKind::Machine) || m.machinesTrack() == t
				|| m.coloursTrack() == t;
			_g.setColour(colour.withAlpha((buttonHot ? 0.56f : 0.42f) * (silent ? 0.45f : 1.0f)));
			_g.fillRoundedRectangle(b, 3.0f);
			_g.setColour(rgb(g_bright, silent ? 0.45f : 1.0f));
			chevron(_g, b.getRight() - 7.5f, b.getCentreY(), true);
			// Long machine names (SWAVE-PULS) get a smaller size rather than an ellipsis.
			const auto name = utf8(m.trackName(t));
			auto size = 12.0f;
			while(size > 8.5f && juce::Font(size).getStringWidthFloat(name) > b.getWidth() - 5.0f - 13.0f)
				size -= 0.5f;
			textAt(_g, m.trackName(t), b.getX() + 5.0f, cy + 4.3f, size, rgb(g_white, silent ? 0.45f : 1.0f));

			// Trig cells, in the track's colour and white while picked, as everything picked on the board is. What a trig
			// carries shows in the track's lanes and mark rows, not on its cell. On the MM a trig that starts only some of
			// amp, filter and LFO, or none, is hollow; its rows show which.
			for(int s = 0; s < steps; ++s)
			{
				if(!m.trig(t, s))
					continue;
				const auto r = rect(m.trigRect(t, s));
				const auto picked = m.isPicked(t, s);
				const auto partial = m.partial(t, s);
				const auto radius = std::min(3.0f, r.getWidth() / 2);
				const auto dim = silent ? 0.4f : 1.0f;
				if(partial)
				{
					_g.setColour(picked ? rgb(g_white, 0.16f * dim) : colour.withAlpha(0.14f * dim));
					_g.fillRoundedRectangle(r, radius);
					_g.setColour(picked ? rgb(g_white, 0.95f * dim) : colour.withAlpha(0.85f * dim));
					_g.drawRoundedRectangle(r.reduced(0.6f), radius, picked ? 1.25f : 1.2f);
				}
				else
				{
					_g.setColour(picked ? rgb(g_white, 0.92f * dim) : colour.withAlpha(0.55f * dim));
					_g.fillRoundedRectangle(r, radius);
				}
			}
		}

		// Where a paste goes, once there is something to paste; and where a moved selection would land.
		if(const auto c = m.pasteAt(); c && !m.movePreview())
		{
			_g.setColour(rgb(g_soft, 0.55f));
			_g.drawRoundedRectangle(rect(m.cell(c->track, c->step)).reduced(1.0f), 2.0f, 1.0f);
		}
		if(const auto& move = m.movePreview())
		{
			for(const auto& p : m.picked())
			{
				const auto r = rect(m.trigRect(p.track + move->tracks, p.step + move->steps));
				const auto radius = std::min(3.0f, r.getWidth() / 2);
				_g.setColour(rgb(m.trackColour(p.track), 0.35f));
				_g.fillRoundedRectangle(r, radius);
				_g.setColour(rgb(m.trackColour(p.track)));
				_g.drawRoundedRectangle(r.reduced(0.6f), radius, 1.25f);
			}
		}

		if(playStep >= 0 && playStep < steps)
		{
			_g.setColour(juce::Colours::white.withAlpha(0.5f));
			_g.fillRect(m.stepX(playStep), top, 1.0f, bottom - top);
		}
	}

	void SequencerView::paintValueBoxes(juce::Graphics& _g) const
	{
		// The pattern's speed, a button that opens the speeds; its swing and accent, and the machine's tempo, fields.
		const auto& m = m_model;
		if(!m.hasView())
			return;
		const auto& hover = m.hover();
		const auto speed = rect(m.speedBox());
		const auto speedHot = hover.kind == HitKind::Speed || m.speedsOpen();
		_g.setColour(rgb(speedHot ? g_tabOn : g_button));
		_g.fillRoundedRectangle(speed, 4.0f);
		text(_g, Model::speedName(m.speed()), speed.withTrimmedLeft(9.0f), 12.5f, rgb(g_bright));
		_g.setColour(rgb(speedHot ? g_bright : g_label));
		chevron(_g, speed.getRight() - 11.0f, speed.getCentreY(), true);

		const auto dragging = [&](const HitKind _kind, const int _value)
		{
			return m_gesture == Gesture::Value && m_valueKind == _kind ? m_valueSent : _value;
		};
		paintField(_g, m.swingBox(), HitKind::Swing, "Swing ", std::to_string(dragging(HitKind::Swing, m.swing())) + "%",
			false);
		paintField(_g, m.accentBox(), HitKind::Accent, "Accent ", std::to_string(dragging(HitKind::Accent, m.accent())),
			false);
		// The tempo in tenths of a bpm while dragged; the machine keeps it in 24ths.
		const auto tenths = m_gesture == Gesture::Value && m_valueKind == HitKind::Tempo ? m_valueSent
			: (m.tempo() * 10 + 12) / 24;
		if(m.tempo() > 0)
			paintField(_g, m.tempoBox(), HitKind::Tempo, " bpm", std::to_string(tenths / 10) + '.'
				+ std::to_string(tenths % 10), true);
	}

	void SequencerView::paintField(juce::Graphics& _g, const Model::Rect& _r, const HitKind _kind,
		const std::string& _label, const std::string& _value, const bool _valueFirst) const
	{
		// A field, sunk into the bar where buttons stand out of it: a drag up or down sets its value, a double-click
		// types one. The value bright, what it is greyed.
		if(_r.empty())
			return;
		const auto r = rect(_r);
		const auto typing = m_typing && m_typing->kind == _kind;
		const auto dragged = (m_gesture == Gesture::Value && m_valueKind == _kind)
			|| (m_gesture == Gesture::Length && _kind == HitKind::Length);
		const auto hot = typing || dragged || m_model.hover().kind == _kind;
		_g.setColour(rgb(g_well));
		_g.fillRoundedRectangle(r, 4.0f);
		_g.setColour(rgb(hot ? g_wellEdgeHot : g_wellEdge));
		_g.drawRoundedRectangle(r.reduced(0.5f), 4.0f, 1.0f);

		constexpr float size = 12.5f;
		const juce::Font font(size);
		const auto baseline = r.getCentreY() + 4.5f;
		if(typing)
		{
			// What is typed, and the caret after it.
			const auto x = r.getX() + 8.0f;
			textAt(_g, m_typing->text, x, baseline, size, rgb(g_white));
			_g.setColour(rgb(g_white));
			_g.fillRect(x + font.getStringWidthFloat(utf8(m_typing->text)) + 1.0f, r.getY() + 5.0f, 1.0f, r.getHeight() - 10.0f);
			return;
		}
		const auto& first = _valueFirst ? _value : _label;
		const auto& second = _valueFirst ? _label : _value;
		const auto w1 = font.getStringWidthFloat(utf8(first));
		const auto w2 = font.getStringWidthFloat(utf8(second));
		const auto x = r.getCentreX() - (w1 + w2) / 2;
		textAt(_g, first, x, baseline, size, rgb(_valueFirst ? g_bright : g_caption));
		textAt(_g, second, x + w1, baseline, size, rgb(_valueFirst ? g_caption : g_bright));
	}

	void SequencerView::paintSpeeds(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		if(!m.speedsOpen())
			return;
		const auto r = rect(m.speedsRect());
		juce::DropShadow(juce::Colours::black.withAlpha(0.5f), 28, {0, 10}).drawForRectangle(_g, r.toNearestInt());
		_g.setColour(rgb(g_menu));
		_g.fillRoundedRectangle(r, 6.0f);
		_g.setColour(rgb(g_menuEdge));
		_g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
		const auto& hover = m.hover();
		for(int k = 0; k < m.speeds(); ++k)
		{
			const auto cell = rect(m.speedCell(k));
			const auto current = k == m.speed();
			const auto hot = hover.kind == HitKind::SpeedCell && hover.param == k;
			if(current || hot)
			{
				_g.setColour(rgb(current ? g_toggleOn : g_menuHover));
				_g.fillRoundedRectangle(cell, 3.0f);
			}
			text(_g, Model::speedName(k), cell.withTrimmedLeft(8.0f), 12.5f, rgb(current || hot ? g_white : g_text));
		}
	}

	void SequencerView::paintColours(juce::Graphics& _g) const
	{
		// A track's colours: Auto, the track's own by its place, then the palette; the one it has outlined.
		const auto& m = m_model;
		const auto t = m.coloursTrack();
		if(t < 0)
			return;
		const auto r = rect(m.coloursRect());
		juce::DropShadow(juce::Colours::black.withAlpha(0.5f), 28, {0, 10}).drawForRectangle(_g, r.toNearestInt());
		_g.setColour(rgb(g_menu));
		_g.fillRoundedRectangle(r, 6.0f);
		_g.setColour(rgb(g_menuEdge));
		_g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
		const auto& hover = m.hover();
		const auto own = m.ownColour(t);
		const auto swatch = [&](const int _index, const uint32_t _colour, const bool _on)
		{
			const auto c = rect(m.colourCell(_index));
			const auto hot = hover.kind == HitKind::ColourCell && hover.param == _index;
			_g.setColour(rgb(_colour));
			_g.fillRoundedRectangle(c, 3.0f);
			if(_on || hot)
			{
				_g.setColour(rgb(_on ? g_white : g_label));
				_g.drawRoundedRectangle(c.expanded(2.0f), 4.5f, 1.3f);
			}
			return hot;
		};
		const auto autoHot = swatch(-1, m.autoColour(t), own == 0);
		const auto a = rect(m.colourCell(-1));
		textAt(_g, "Auto", a.getRight() + 8.0f, a.getCentreY() + 4.0f, 12.0f, rgb(autoHot ? g_bright : g_text));
		for(int i = 0; i < Model::g_colours; ++i)
			swatch(i, Model::paletteColour(i), own == Model::paletteColour(i));
	}

	void SequencerView::paintMachines(juce::Graphics& _g) const
	{
		// Every machine, by family; the track's own lit.
		const auto& m = m_model;
		const auto t = m.machinesTrack();
		if(t < 0)
			return;
		const auto r = rect(m.machinesRect());
		juce::DropShadow(juce::Colours::black.withAlpha(0.5f), 28, {0, 10}).drawForRectangle(_g, r.toNearestInt());
		_g.setColour(rgb(g_menu));
		_g.fillRoundedRectangle(r, 6.0f);
		_g.setColour(rgb(g_menuEdge));
		_g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
		textAt(_g, "Track " + std::to_string(t + 1) + " machine", r.getX() + Model::g_menuPad + 6.0f,
			r.getY() + Model::g_menuPad + 14.0f, 12.0f, rgb(g_bright));
		for(const auto& h : m.machineHeadings())
		{
			const auto area = rect(h.rect);
			if(!h.column)
			{
				textAt(_g, h.text, area.getX() + 6.0f, area.getBottom() - 6.5f, 11.0f, rgb(g_label));
				continue;
			}
			// A family over its column: its name, then what it is.
			const auto baseline = area.getBottom() - 5.0f;
			textAt(_g, h.text, area.getX() + 2.0f, baseline, 11.0f, rgb(g_text));
			const auto width = juce::Font(11.0f).getStringWidthFloat(utf8(h.text));
			textAt(_g, h.detail, area.getX() + 2.0f + width + 5.0f, baseline, 11.0f, rgb(g_label));
		}
		const auto& hover = m.hover();
		const auto current = m.machineId(t);
		for(const auto& c : m.machineCells())
		{
			const auto cell = rect(c.rect);
			const auto hot = hover.kind == HitKind::MachineCell && hover.param == c.id;
			_g.setColour(rgb(c.id == current ? g_toggleOn : hot ? g_menuHover : g_patternCell));
			_g.fillRoundedRectangle(cell, 3.0f);
			// A long name gets narrower before it gets cut.
			_g.setColour(rgb(c.id == current || hot ? g_white : g_text));
			_g.setFont(juce::Font(11.0f));
			_g.drawFittedText(utf8(c.label), cell.reduced(3.0f, 0.0f).toNearestInt(), juce::Justification::centred, 1,
				0.8f);
		}
	}

	void SequencerView::paintMarks(juce::Graphics& _g) const
	{
		// An open track's marks: a row of steps for each, lit in the track's colour and white on a picked trig; on the MD,
		// with its switch on, in grey, the pattern's steps that play for every track.
		const auto& m = m_model;
		const auto& hover = m.hover();
		static const char* const names[] = {"Accent", "Slide", "Swing", "Amp", "Filter", "LFO"};
		for(const auto& item : m.items())
		{
			if(item.param != Model::g_marks)
				continue;
			const auto t = item.track;
			for(int r = 0; r < m.markRows(); ++r)
			{
				const auto flag = m.markFlag(r);
				const auto all = m.markAll(flag);
				const auto y = m.marksTop(t) + Model::g_markRow * static_cast<float>(r);
				textAt(_g, names[static_cast<int>(flag)], m.sliderX() + 2.0f, y + Model::g_markRow - 3.5f, 9.5f, rgb(g_label));
				if(const auto a = m.markAllRect(t, r); a.w > 0)
				{
					const auto hot = hover.kind == HitKind::MarkAll && hover.track == t && hover.param == static_cast<int>(flag);
					_g.setColour(rgb(all ? 0x5a616b : g_button));
					_g.fillRoundedRectangle(rect(a), 2.0f);
					textAt(_g, "All", a.x + a.w / 2, a.y + a.h - 2.5f, 8.5f, rgb(all ? g_white : hot ? g_bright : g_faint),
						Align::Centre);
				}
				for(int s = 0; s < m.steps(); ++s)
				{
					const auto c = rect(m.markCell(t, r, s));
					const auto hot = hover.kind == HitKind::Mark && hover.track == t && hover.step == s
						&& hover.param == static_cast<int>(flag);
					if(m.mark(t, s, flag))
						_g.setColour(all ? rgb(g_soft, 0.8f) : m.isPicked(t, s) ? rgb(g_white, 0.9f) : rgb(m.trackColour(t), 0.85f));
					else
						_g.setColour(rgb(g_button, hot ? 1.0f : 0.6f));
					_g.fillRoundedRectangle(c, 1.5f);
				}
			}
		}
	}

	void SequencerView::paintLanes(juce::Graphics& _g) const
	{
		// Lock lanes, drawn as automation is in Live: a faint grey line across the pattern at the kit's value, stepping
		// to each lock's value across its trig's cell in the track's colour. Selected trigs' segments, and the one under
		// the pointer, show brighter. Where cells are wide enough each lock prints its value in the half of the lane the
		// line leaves; selected trigs, and the one under the pointer, always do.
		const auto& m = m_model;
		const auto x0 = Model::g_gutter;
		const auto sw = m.stepWidth();
		const auto roomy = sw >= Model::g_roomyStep;
		const auto& hover = m.hover();
		for(const auto& item : m.items())
		{
			if(item.param < 0)
				continue;
			const auto t = item.track;
			const auto p = item.param;
			const auto lt = item.y - m.scroll();
			const auto lh = item.h;
			if(lt > m.height() || lt + lh < m.rowsTop())
				continue;
			const auto colour = rgb(m.trackColour(t));
			const auto base = m.base(t, p);

			// Values never run together: one that would touch its neighbour on its line is left out, and the
			// hovered segment's value always shows.
			const juce::Font valueFont(9.5f);
			const auto valueOf = [&](const int _step)
			{
				const auto l = m.lock(t, _step, p);
				return l ? static_cast<int>(*l) : base;
			};
			const auto valueSpan = [&](const int _step, const int _value)
			{
				const auto w = valueFont.getStringWidthFloat(utf8(m.valueText(p, _value)));
				const auto left = m.stepX(_step) + sw / 2 - w / 2;
				return juce::Range<float>(left, left + w);
			};
			const auto hotStep = hover.kind == HitKind::Lane && hover.track == t && hover.param == p ? hover.step : -1;
			const auto hotValue = hotStep >= 0 && m.trig(t, hotStep) ? valueOf(hotStep) : -1;
			const auto hotSpan = hotValue >= 0 ? valueSpan(hotStep, hotValue) : juce::Range<float>();
			float lastRight[2] = {-1.0e9f, -1.0e9f};
			constexpr float gap = 4.0f;

			auto lastY = -1.0f;
			for(int s = 0; s < m.steps(); ++s)
			{
				const auto trig = m.trig(t, s);
				const auto picked = trig && m.isPicked(t, s);
				const auto x = m.stepX(s);
				if(picked)
				{
					_g.setColour(juce::Colours::white.withAlpha(0.06f));
					_g.fillRect(x + 1.0f, lt + 1.0f, sw - 2.0f, lh - 2.0f);
				}
				const auto l = trig ? m.lock(t, s, p) : std::nullopt;
				const auto v = l ? static_cast<int>(*l) : base;
				if(v < 0)
				{
					lastY = -1.0f;
					continue;
				}
				const auto y = m.laneValueY(lt, v);
				const auto hot = trig && hover.kind == HitKind::Lane && hover.track == t && hover.param == p
					&& hover.step == s;
				// The step into and out of a lock.
				if(lastY >= 0.0f && std::abs(lastY - y) > 0.5f)
				{
					_g.setColour(colour.withAlpha(0.5f));
					_g.fillRect(x - 0.5f, std::min(lastY, y), 1.0f, std::abs(lastY - y));
				}
				lastY = y;
				const auto thickness = hot ? 2.5f : l || picked ? 1.75f : 1.25f;
				if(picked)
					_g.setColour(rgb(l ? g_white : g_label));
				else
					_g.setColour(l ? colour : rgb(g_grey, 0.4f));
				_g.fillRect(x, y - thickness / 2, sw, thickness);
				if((roomy && l) || picked || hot)
				{
					const auto low = v >= 64;
					const auto span = valueSpan(s, v);
					auto& right = lastRight[low ? 1 : 0];
					const auto clear = span.getStart() >= right + gap
						&& (hotValue < 0 || (hotValue >= 64) != low
							|| span.getEnd() + gap <= hotSpan.getStart() || span.getStart() >= hotSpan.getEnd() + gap);
					if(hot || clear)
					{
						const auto baseline = low ? lt + lh - Model::g_laneMargin : lt + 10.0f;
						const auto c = picked || hot ? rgb(l ? g_white : g_label) : colour.withAlpha(0.85f);
						textAt(_g, m.valueText(p, v), x + sw / 2, baseline, 9.5f, c, Align::Centre);
						right = span.getEnd();
					}
				}
			}
		}
	}

	void SequencerView::paintNotes(juce::Graphics& _g) const
	{
		// The MM's notes lane, a piano roll as in Live: a row per note, the black keys' darker, a firmer line under each
		// C; a keyboard at its start with the Cs named; each trig's note across its step in the track's colour.
		constexpr float keyboard = 18.0f;
		const auto& m = m_model;
		const auto x0 = Model::g_gutter;
		const auto x1 = Model::g_gutter + m.stepsWidth();
		const auto& hover = m.hover();
		const auto black = [](const int _note)
		{
			const auto k = _note % 12;
			return k == 1 || k == 3 || k == 6 || k == 8 || k == 10;
		};
		for(const auto& item : m.items())
		{
			if(item.param != Model::g_notes)
				continue;
			const auto t = item.track;
			const auto top = item.y - m.scroll();
			if(top > m.height() || top + item.h < m.rowsTop())
				continue;
			const auto colour = rgb(m.trackColour(t));
			const auto silent = m.silent(t);
			// The keyboard: white keys under all, a line where two white keys meet, black keys over them.
			const auto kx = x0 - keyboard - 2.0f;
			const auto ky = m.noteY(t, m.noteHigh(t));
			_g.setColour(rgb(0x7d838c));
			_g.fillRect(kx, ky, keyboard, m.noteY(t, m.noteLow(t)) + Model::g_semitone - ky);
			for(int n = m.noteLow(t); n <= m.noteHigh(t); ++n)
			{
				const auto y = m.noteY(t, n);
				if(black(n))
				{
					_g.setColour(juce::Colours::black.withAlpha(0.22f));
					_g.fillRect(x0, y, x1 - x0, Model::g_semitone);
					_g.setColour(rgb(0x1b1d21));
					_g.fillRect(kx, y, keyboard * 0.6f, Model::g_semitone);
				}
				if(n % 12 == 0 || n % 12 == 5)
				{
					_g.setColour(rgb(0x1b1d21));
					_g.fillRect(kx, y + Model::g_semitone - 0.5f, keyboard, 1.0f);
				}
				if(n % 12 == 0)
				{
					_g.setColour(juce::Colours::black.withAlpha(0.45f));
					_g.fillRect(x0, y + Model::g_semitone - 0.5f, x1 - x0, 1.0f);
					textAt(_g, Model::noteName(n), kx - 5.0f, y + Model::g_semitone / 2 + 3.3f, 9.5f, rgb(g_label),
						Align::Right);
				}
			}

			const auto hotStep = hover.kind == HitKind::Note && hover.track == t ? hover.step : -1;
			int pickedLo = 128, pickedHi = -1;
			for(int s = 0; s < m.steps(); ++s)
			{
				const auto r = m.noteRect(t, s);
				if(r.empty())
					continue;
				const auto n = m.note(t, s);
				const auto picked = m.isPicked(t, s);
				const auto hot = s == hotStep && hover.param == n;
				if(picked)
				{
					pickedLo = std::min(pickedLo, n);
					pickedHi = std::max(pickedHi, n);
				}
				auto c = picked ? rgb(g_white) : hot ? colour.brighter(0.3f) : colour;
				if(silent)
					c = c.withMultipliedAlpha(0.45f);
				_g.setColour(c);
				_g.fillRoundedRectangle(rect(r), 1.5f);
			}

			// Where notes dragged across would land.
			if(const auto& move = m.movePreview(); move && move->tracks == 0)
			{
				for(const auto step : m.pickedSteps(t))
				{
					const auto r = m.noteRect(t, step);
					if(r.empty())
						continue;
					const auto to = rect(r).translated(m.stepWidth() * static_cast<float>(move->steps), 0.0f);
					_g.setColour(colour.withAlpha(0.35f));
					_g.fillRoundedRectangle(to, 1.5f);
					_g.setColour(colour);
					_g.drawRoundedRectangle(to.reduced(0.5f), 1.5f, 1.0f);
				}
			}

			// At the lane's end: the note under the pointer, or the selected notes'.
			std::string label;
			if(hotStep >= 0 && m.note(t, hotStep) == hover.param)
				label = Model::noteName(hover.param);
			else if(pickedHi >= 0)
				label = pickedLo == pickedHi ? Model::noteName(pickedLo)
					: Model::noteName(pickedLo) + "\xe2\x80\x93" + Model::noteName(pickedHi);
			if(!label.empty())
				textAt(_g, label, x1 + 8.0f, top + 13.0f, 10.0f, rgb(pickedHi >= 0 ? g_white : g_soft));
		}
	}

	void SequencerView::paintSliders(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		const auto& hover = m.hover();
		for(int t = 0; t < m.tracks(); ++t)
		{
			if(m.rowTop(t) > m.height() || m.trackBottom(t) < m.rowsTop())
				continue;
			// A slider lights with every one an edit from the one under the pointer would move.
			const auto hot = [&](const int _param) { return hover.kind == HitKind::Slider && m.lit(t, _param); };

			// Each lane's slider, at its end.
			const auto& lanes = m.lanes(t);
			for(size_t i = 0; i < lanes.size(); ++i)
				paintSlider(_g, m.sliderRect(t, static_cast<int>(i)), t, lanes[i], hot(lanes[i]));

			// The pages shown, in the column on the right.
			for(const auto& page : m.pages(t))
			{
				_g.setColour(juce::Colours::white.withAlpha(0.035f));
				_g.fillRoundedRectangle(rect(page.panel), 5.0f);
				for(const auto& k : page.sliders)
					paintSlider(_g, k.rect, t, k.param, hot(k.param));
			}
		}
	}

	void SequencerView::paintSlider(juce::Graphics& _g, const Model::Rect& _r, const int _track, const int _param,
		const bool _hot) const
	{
		// A slider after Dear ImGui's: a flat well filled in its track's colour from its start (from its middle for
		// bipolar values) to the value, the parameter's name at its left and the value at its right. Over selected trigs
		// it shows their values, filled from the lowest to the highest where they differ.
		const auto& m = m_model;
		const auto r = rect(_r);
		const auto st = m.sliderState(_track, _param);
		constexpr auto radius = 2.5f;
		_g.setColour(rgb(_hot ? g_sliderWellHot : g_sliderWell));
		_g.fillRoundedRectangle(r, radius);
		const auto xOf = [&](const int _value)
		{
			return r.getX() + r.getWidth() * static_cast<float>(_value) / Model::g_maxValue;
		};
		if(m.bipolar(_param))
		{
			_g.setColour(rgb(g_sliderFill));
			_g.fillRect(xOf(64) - 0.5f, r.getY(), 1.0f, r.getHeight());
		}
		if(st.lo >= 0)
		{
			auto from = xOf(st.lo);
			auto to = xOf(st.hi);
			if(st.lo == st.hi)
			{
				const auto zero = m.bipolar(_param) ? xOf(64) : r.getX();
				from = std::min(zero, to);
				to = std::max(zero, to);
			}
			// A value at the start, or at the middle, still shows as a hairline.
			if(to - from < 1.5f)
			{
				from = std::clamp(from - 0.75f, r.getX(), r.getRight() - 1.5f);
				to = from + 1.5f;
			}
			juce::Graphics::ScopedSaveState state(_g);
			juce::Path well;
			well.addRoundedRectangle(r, radius);
			_g.reduceClipRegion(well);
			const auto colour = rgb(m.trackColour(_track));
			_g.setColour(colour.withAlpha((_hot ? 0.54f : 0.38f) * (m.silent(_track) ? 0.45f : 1.0f)));
			_g.fillRect(juce::Rectangle<float>::leftTopRightBottom(from, r.getY(), to, r.getBottom()));
		}

		// The value, then the name in the room left; a long name gets a smaller size, then an ellipsis.
		constexpr auto size = 9.5f;
		const auto value = st.lo >= 0 ? m.rangeText(_param, st.lo, st.hi) : std::string();
		const auto inner = r.reduced(4.0f, 0.0f);
		text(_g, value, inner, size, rgb(g_bright), juce::Justification::centredRight);
		const auto name = utf8(m.label(_track, _param));
		const auto room = inner.getWidth() - juce::Font(size).getStringWidthFloat(utf8(value)) - 4.0f;
		auto nameSize = size;
		while(nameSize > 7.5f && juce::Font(nameSize).getStringWidthFloat(name) > room)
			nameSize -= 0.5f;
		const auto picked = m.isSliderPicked(_track, _param);
		const auto lit = m.lit(_track, _param) || m.menuLit(_track);
		text(_g, m.label(_track, _param), inner.withWidth(std::max(0.0f, room)), nameSize,
			rgb(lit || _hot || picked ? g_white : g_soft));
		// A picked slider is outlined in white.
		if(picked)
		{
			_g.setColour(rgb(g_white));
			_g.drawRoundedRectangle(r.expanded(1.5f), radius + 1.5f, 1.3f);
		}
	}

	void SequencerView::paintOpenButton(juce::Graphics& _g) const
	{
		if(!m_openCanvas)
			return;
		const auto size = m_openCanvas->GetBox().GetSize(Rml::BoxArea::Content);
		if(size.x <= 0)
			return;
		juce::Graphics::ScopedSaveState state(_g);
		_g.addTransform(juce::AffineTransform::scale(size.x / 60.0f));
		const juce::Rectangle<float> r(0.0f, 0.0f, 60.0f, 22.0f);
		_g.setColour(rgb(m_openHot ? g_tabOn : g_button));
		_g.fillRoundedRectangle(r, 4.0f);
		text(_g, "Pattern", r, 12.5f, rgb(g_bright), juce::Justification::centred);
	}

	void SequencerView::showOpenButton(const bool _show)
	{
		if(!m_openButton || _show == m_openShown)
			return;
		m_openShown = _show;
		m_openHot = false;
		if(_show)
			m_openButton->RemoveProperty(Rml::PropertyId::Display);
		else
			m_openButton->SetProperty(Rml::PropertyId::Display, Rml::Style::Display::None);
		if(m_openCanvas)
			m_openCanvas->repaint();
	}

	void SequencerView::paintMenu(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		if(!m.menuOpen())
			return;
		const auto r = rect(m.menuRect());
		juce::DropShadow(juce::Colours::black.withAlpha(0.5f), 28, {0, 10}).drawForRectangle(_g, r.toNearestInt());
		_g.setColour(rgb(g_menu));
		_g.fillRoundedRectangle(r, 6.0f);
		_g.setColour(rgb(g_menuEdge));
		_g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
		textAt(_g, m.menuTitle(), r.getX() + Model::g_menuPad + 6.0f, r.getY() + Model::g_menuPad + 14.0f, 12.0f,
			rgb(g_bright));

		const auto& hover = m.hover();
		const auto colour = rgb(m.trackColour(m.menuTrack()));
		const auto rowHot = [&](const int _param)
		{
			return hover.kind == HitKind::MenuToggle && hover.param == _param;
		};
		// A row toggles as a whole; its icon on the right shows whether its lane, or the marks, show.
		const auto toggle = [&](const Model::Rect& _row, const bool _on, const bool _hot, const auto& _icon)
		{
			if(_hot)
			{
				_g.setColour(rgb(g_menuHover));
				_g.fillRoundedRectangle(rect(_row), 3.0f);
			}
			const Model::Rect r{_row.right() - 2.0f - 22.0f, _row.y + 1.0f, 22.0f, _row.h - 2.0f};
			if(_on)
			{
				_g.setColour(rgb(g_toggleOn));
				_g.fillRoundedRectangle(rect(r), 3.0f);
			}
			_g.setColour(rgb(_on || _hot ? g_bright : g_faint));
			_icon(_g, r.x + (r.w - 12.0f) / 2, r.y + (r.h - 12.0f) / 2);
		};

		// The marks, then a column per group, its rows their lanes.
		const auto marks = m.menuMarks();
		const auto marksOn = m.menuShowsMarks();
		const auto marksHot = hover.kind == HitKind::MenuMarks;
		toggle(marks, marksOn, marksHot, marksIcon);
		textAt(_g, m.hasNotes() ? "Amp, filter, LFO, slide, swing" : "Accent, slide, swing", marks.x + 6.0f,
			marks.y + 14.0f, 12.0f, rgb(marksHot ? g_bright : marksOn ? g_text : g_label));

		const auto groups = m.groups();
		for(const auto& column : m.menuColumns())
		{
			const auto& h = column.heading;
			textAt(_g, groups[static_cast<size_t>(column.group)].name, h.row.x + 6.0f, h.row.y + 14.0f, 10.5f,
				rgb(column.items.empty() ? g_off : g_caption));
			for(const auto& item : column.items)
			{
				const auto hot = rowHot(item.param);
				const auto on = m.menuShows(item.param);
				toggle(item.row, on, hot, laneIcon);
				const auto tracks = m.menuTracks();
				if(std::any_of(tracks.begin(), tracks.end(), [&](const int _t) { return m.hasLocks(_t, item.param); }))
				{
					_g.setColour(colour);
					circle(_g, item.row.x + 8.5f, item.row.y + item.row.h / 2, 2.5f);
				}
				// Long names stop short of the toggle.
				auto label = utf8(m.label(m.menuTrack(), item.param));
				const juce::Font font(12.0f);
				const auto ellipsis = juce::String::fromUTF8("\xe2\x80\xa6");
				const auto room = item.row.w - 17.0f - 30.0f;
				if(font.getStringWidthFloat(label) > room)
				{
					while(label.isNotEmpty() && font.getStringWidthFloat(label + ellipsis) > room)
						label = label.dropLastCharacters(1);
					label += ellipsis;
				}
				textAt(_g, label.toStdString(), item.row.x + 17.0f, item.row.y + 14.0f, 12.0f,
					rgb(hot ? g_bright : on ? g_text : g_label));
			}
		}
	}

	// Patterns

	bool SequencerView::tickPatterns(const double _nowMilliseconds)
	{
		m_now = _nowMilliseconds;
		auto changed = false;
		// Stopped, the machine takes a pattern at once: a cue it did not take is dropped.
		if(m_model.cued() >= 0 && !m_model.playing() && _nowMilliseconds - m_cuedAt > g_cueTimeoutMilliseconds)
		{
			m_model.clearCue();
			changed = true;
		}
		const auto blink = m_model.cued() >= 0 && std::fmod(_nowMilliseconds, 2 * g_blinkMilliseconds)
			< g_blinkMilliseconds;
		changed |= blink != m_blink;
		m_blink = blink;
		return changed;
	}

	void SequencerView::launch(const int _pattern)
	{
		if(_pattern < 0 || _pattern == m_model.machinePattern())
			return;
		m_model.cue(_pattern);
		m_cuedAt = m_now;
		m_blink = true;
		if(m_selectPattern)
			m_selectPattern(_pattern);
	}

	// A pattern's triangle: green while the machine plays it, light while it is the machine's, stopped, and blinking
	// green while cued.
	juce::Colour SequencerView::launchColour(const int _pattern) const
	{
		const auto& m = m_model;
		if(_pattern == m.machinePattern())
			return rgb(m.playing() ? g_launchOn : g_soft);
		if(_pattern == m.cued())
			return rgb(m_blink ? g_launchOn : g_dim);
		return rgb(g_dim);
	}

	void SequencerView::paintPatternsBar(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		const auto& hover = m.hover();
		const auto shown = m.shownPattern();
		const auto cy = Model::g_topBar / 2;

		// The pattern shown, one button in two: its triangle plays it, its name opens the patterns.
		const auto launchButton = rect(m.launchButton());
		const auto picker = rect(m.patternButton());
		const auto whole = launchButton.getUnion(picker);
		_g.setColour(rgb(g_button));
		_g.fillRoundedRectangle(whole, 4.0f);
		// A half lit, rounded on its outer side only.
		const auto half = [&](const juce::Rectangle<float> _r, const bool _left)
		{
			juce::Path p;
			p.addRoundedRectangle(_r.getX(), _r.getY(), _r.getWidth(), _r.getHeight(), 4.0f, 4.0f, _left, !_left, _left,
				!_left);
			_g.setColour(rgb(g_tabOn));
			_g.fillPath(p);
		};
		if(hover.kind == HitKind::Launch)
			half(launchButton, true);
		if(m.patternsOpen() || hover.kind == HitKind::Patterns)
			half(picker, false);
		_g.setColour(rgb(g_bar));
		_g.fillRect(launchButton.getRight(), whole.getY(), picker.getX() - launchButton.getRight(), whole.getHeight());
		_g.setColour(shown < 0 ? rgb(g_off) : launchColour(shown));
		triangle(_g, launchButton.getCentreX() + 1.0f, cy, 9.0f);

		text(_g, shown < 0 ? std::string("-") : Model::patternName(shown), picker.withTrimmedLeft(9.0f), 13.0f,
			rgb(g_bright), juce::Justification::centredLeft, true);
		_g.setColour(rgb(g_label));
		chevron(_g, picker.getRight() - 11.0f, cy, true);

		// The length, a field.
		if(m.hasView())
			paintField(_g, m.lengthBox(), HitKind::Length, " steps",
				std::to_string(m_gesture == Gesture::Length ? m_lengthSent : m.steps()), true);

		// Showing another pattern than the machine's: the machine's, to go back to it.
		if(const auto follow = m.followButton(); !follow.empty())
		{
			const auto r = rect(follow);
			_g.setColour(rgb(hover.kind == HitKind::Follow ? g_tabOn : g_well));
			_g.fillRoundedRectangle(r, 4.0f);
			_g.setColour(launchColour(m.machinePattern()));
			triangle(_g, r.getX() + 11.0f, cy, 8.0f);
			text(_g, Model::patternName(m.machinePattern()), r.withTrimmedLeft(19.0f), 12.5f,
				rgb(hover.kind == HitKind::Follow ? g_bright : g_text), juce::Justification::centredLeft);
		}
	}

	void SequencerView::paintPatterns(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		if(!m.patternsOpen())
			return;
		const auto r = rect(m.patternsRect());
		juce::DropShadow(juce::Colours::black.withAlpha(0.5f), 28, {0, 10}).drawForRectangle(_g, r.toNearestInt());
		_g.setColour(rgb(g_menu));
		_g.fillRoundedRectangle(r, 6.0f);
		_g.setColour(rgb(g_menuEdge));
		_g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
		textAt(_g, "Patterns", r.getX() + Model::g_menuPad + 6.0f, r.getY() + Model::g_menuPad + 14.0f, 12.0f,
			rgb(g_bright));

		const auto& hover = m.hover();
		for(int p = 0; p < Model::g_patterns; ++p)
		{
			const auto cell = m.patternCell(p);
			const auto c = rect(cell);
			const auto shown = p == m.shownPattern();
			const auto hot = (hover.kind == HitKind::PatternCell || hover.kind == HitKind::PatternLaunch)
				&& hover.pattern == p;
			_g.setColour(rgb(shown ? g_toggleOn : hot ? g_menuHover : g_patternCell));
			_g.fillRoundedRectangle(c, 3.0f);
			const auto launchHot = hot && hover.kind == HitKind::PatternLaunch;
			_g.setColour(launchHot ? rgb(g_bright) : launchColour(p));
			triangle(_g, c.getX() + Model::g_patternLaunch / 2 + 1.0f, c.getCentreY(), 7.0f);
			text(_g, Model::patternName(p), c.withTrimmedLeft(Model::g_patternLaunch - 1.0f), 11.5f,
				rgb(shown || (hot && !launchHot) ? g_bright : g_label), juce::Justification::centred);
		}
	}

	bool SequencerView::pointerToBoard(const Rml::Event& _event, float& _x, float& _y) const
	{
		if(!m_canvas)
			return false;
		const auto mouse = juceRmlUi::helper::getMousePos(_event);
		const auto offset = m_canvas->GetAbsoluteOffset(Rml::BoxArea::Content);
		const auto size = m_canvas->GetBox().GetSize(Rml::BoxArea::Content);
		if(size.x <= 0 || size.y <= 0)
			return false;
		_x = (mouse.x - offset.x) / size.x * m_model.width();
		_y = (mouse.y - offset.y) / size.y * m_model.height();
		return true;
	}

	void SequencerView::setHover(const Model::Hit& _hit)
	{
		if(_hit == m_model.hover())
			return;
		m_model.setHover(_hit);
		repaint();
	}

	void SequencerView::onMouseMove(const Rml::Event& _event)
	{
		// A drag keeps what it took hold of.
		float x, y;
		if(m_gesture != Gesture::None || !pointerToBoard(_event, x, y))
			return;
		auto hit = m_model.hitTest(x, y);
		if(hit.kind == HitKind::MenuOutside)
			hit = {};
		setHover(hit);
	}

	void SequencerView::onScroll(Rml::Event& _event)
	{
		if(!m_canvas || m_model.menuOpen() || m_model.patternsOpen() || m_model.speedsOpen()
			|| m_model.machinesTrack() >= 0 || m_model.coloursTrack() >= 0 || m_gesture != Gesture::None
			|| m_model.maxScroll() <= 0)
			return;
		const auto size = m_canvas->GetBox().GetSize(Rml::BoxArea::Content);
		if(size.x <= 0)
			return;
		const auto dy = juceRmlUi::helper::getMouseWheelDelta(_event).y * g_wheelUnit * m_model.width() / size.x;
		m_model.scrollBy(dy);
		_event.StopPropagation();
		float x, y;
		if(pointerToBoard(_event, x, y))
			m_model.setHover(m_model.hitTest(x, y));
		repaint();
	}

	void SequencerView::onMouseDown(Rml::Event& _event)
	{
		onMouseUp(false);
		// A press anywhere sets what was typed, as leaving a field does.
		endTyping(true);
		float x, y;
		if(juceRmlUi::helper::getMouseButton(_event) == juceRmlUi::MouseButton::Right
			|| juceRmlUi::helper::isContextMenu(_event))
		{
			// A right-click on a track's name opens its colours; anywhere else, the editor's own menu.
			if(!pointerToBoard(_event, x, y))
				return;
			const auto hit = m_model.hitTest(x, y);
			if(hit.kind != HitKind::Machine && hit.kind != HitKind::Name)
				return;
			m_model.openColours(hit.track);
			m_model.setHover({});
			repaint();
			_event.StopPropagation();
			return;
		}
		if(juceRmlUi::helper::getMouseButton(_event) != juceRmlUi::MouseButton::Left || !pointerToBoard(_event, x, y))
			return;
		const auto add = juceRmlUi::helper::getKeyModCtrl(_event) || juceRmlUi::helper::getKeyModCommand(_event);
		const auto range = juceRmlUi::helper::getKeyModShift(_event);
		const auto alt = juceRmlUi::helper::getKeyModAlt(_event);
		const auto hit = m_model.hitTest(x, y);
		m_downX = x;
		m_downY = y;
		m_moved = false;
		m_downHit = hit;
		m_downAdd = add;
		m_downRange = range;

		switch(hit.kind)
		{
		case HitKind::MenuOutside:
			m_model.closeMenu();
			m_model.closePatterns();
			m_model.closeSpeeds();
			m_model.closeMachines();
			m_model.closeColours();
			m_model.setHover({});
			break;
		case HitKind::Launch:
		case HitKind::PatternLaunch:
			launch(hit.pattern);
			break;
		case HitKind::Patterns:
			m_model.openPatterns();
			m_model.setHover({});
			break;
		case HitKind::Follow:
		case HitKind::PatternCell:
			m_model.showPattern(hit.pattern);
			m_model.setHover({});
			if(const auto bridge = m_bridge.lock())
				bridge->watchPattern(m_model.watchedPattern());
			// Stopped, the machine takes the pattern shown, and its kit with it, so Play plays what the board shows.
			// While playing, one pattern can be shown and edited while another is heard.
			if(!m_model.playing())
				launch(hit.pattern);
			break;
		case HitKind::Length:
			// Up or down, a step at a time.
			m_gesture = Gesture::Length;
			m_lengthStart = m_model.steps();
			m_lengthSent = m_lengthStart;
			m_model.setHover(hit);
			break;
		case HitKind::MenuToggle:
			m_model.chooseParam(hit.param);
			break;
		case HitKind::MenuMarks:
			m_model.chooseMarks();
			break;
		case HitKind::PageTab:
			m_model.clickPage(hit.group, add);
			break;
		case HitKind::MenuInside:
			break;
		case HitKind::PlayButton:
			// The button shows what it asked for at once, so the next press is the other one however soon it comes.
			m_transport = m_model.playing() ? md::PanelControl::Stop : md::PanelControl::Play;
			m_playAsked = m_transport == md::PanelControl::Play;
			m_stopUntil = m_playAsked ? 0.0 : m_now + g_stopMilliseconds;
			m_lastClockChange = m_playAsked ? m_now : -1e9;
			m_model.setStep(-1, m_playAsked);
			m_gesture = Gesture::Transport;
			if(m_press)
				m_press(m_transport, true);
			break;
		case HitKind::PanelButton:
			if(m_close)
				m_close();
			return;
		case HitKind::UndoButton:
			applyRestore(m_model.undo());
			break;
		case HitKind::RedoButton:
			applyRestore(m_model.redo());
			break;
		case HitKind::SaveKit:
			if(const auto bridge = m_bridge.lock(); bridge && m_model.kitUnsaved())
				bridge->saveKit(m_model.kitNumber());
			break;
		case HitKind::AutoSave:
			m_model.setAutoSaveKit(!m_model.autoSaveKit());
			if(m_autoSaveKit)
				m_autoSaveKit(m_model.autoSaveKit());
			break;
		case HitKind::Fold:
			m_model.toggleTrack(hit.track, alt);
			break;
		case HitKind::Choice:
			m_model.openMenu(hit.track, hit.bottom, true);
			m_model.setHover({});
			break;
		case HitKind::Name:
			break;
		case HitKind::Mute:
			m_model.clickMute(hit.track);
			break;
		case HitKind::Solo:
			m_model.clickSolo(hit.track, add || range);
			break;
		case HitKind::Note:
			if(m_model.note(hit.track, hit.step) != hit.param)
			{
				// Off the notes: a click clears the selection, a drag sweeps.
				m_gesture = Gesture::Sweep;
				m_sweepBase = add || range ? m_model.picked() : std::vector<Model::Trig>{};
				break;
			}
			// On a note: it joins the selection now, so a drag moves it with the rest.
			m_clickOnUp = m_model.isPicked(hit.track, hit.step);
			if(!m_clickOnUp)
				m_model.clickCell(hit.track, hit.step, add, range);
			m_move = {};
			m_noteMoves.clear();
			for(const auto& p : m_model.picked())
				if(const auto n = m_model.note(p.track, p.step); n >= 0)
					m_noteMoves.push_back({p, n, n});
			m_gesture = Gesture::Note;
			m_model.setHover(hit);
			break;
		case HitKind::Speed:
			m_model.openSpeeds();
			m_model.setHover({});
			break;
		case HitKind::SpeedCell:
			if(hit.param != m_model.speed())
				send(m_model.speedEdit(hit.param));
			m_model.closeSpeeds();
			m_model.setHover({});
			break;
		case HitKind::Swing:
		case HitKind::Accent:
		case HitKind::Tempo:
			m_gesture = Gesture::Value;
			m_valueKind = hit.kind;
			m_valueStart = hit.kind == HitKind::Swing ? m_model.swing() : hit.kind == HitKind::Accent ? m_model.accent()
				: (m_model.tempo() * 10 + 12) / 24;
			m_valueSent = m_valueStart;
			break;
		case HitKind::Machine:
			m_model.openMachines(hit.track);
			m_model.setHover({});
			break;
		case HitKind::MachineCell:
			if(hit.param != m_model.machineId(hit.track))
			{
				m_model.recordMachine(hit.track, hit.param);
				putMachine({hit.track, hit.param, {}, false, {}, {}});
			}
			m_model.closeMachines();
			m_model.setHover({});
			break;
		case HitKind::ColourCell:
			m_model.setTrackColour(hit.track, hit.param < 0 ? 0 : Model::paletteColour(hit.param));
			m_model.closeColours();
			m_model.setHover({});
			break;
		case HitKind::Mark:
			m_gesture = Gesture::Mark;
			m_markTrack = hit.track;
			m_markFlag = static_cast<Model::Mark>(hit.param);
			m_markOn = !m_model.mark(hit.track, hit.step, m_markFlag);
			m_markLast = -1;
			m_markSent = 0;
			markTo(hit.step);
			break;
		case HitKind::MarkAll:
		{
			// The panel's ALL: not a step to undo, as it changes no step.
			const auto flag = static_cast<Model::Mark>(hit.param);
			send(m_model.markAllEdit(flag, !m_model.markAll(flag)));
			break;
		}
		case HitKind::Cell:
			// A click acts when the button comes up. A drag from a trig moves it, with the rest of the selection if it
			// is in it; from an empty step, or with Cmd or shift, it sweeps a rectangle.
			if(!add && !range && m_model.trig(hit.track, hit.step))
			{
				if(!m_model.isPicked(hit.track, hit.step))
					m_model.clickCell(hit.track, hit.step, false, false);
				m_gesture = Gesture::Move;
				m_move = {};
				break;
			}
			m_gesture = Gesture::Sweep;
			m_sweepBase = add || range ? m_model.picked() : std::vector<Model::Trig>{};
			break;
		case HitKind::Slider:
			// Cmd picks or drops the slider. Otherwise one not picked is picked alone, and a drag moves what is picked;
			// a click on a picked one, without a drag, picks it alone once the button comes up.
			if(add)
			{
				m_model.clickSlider(hit.track, hit.param, true);
				break;
			}
			m_clickOnUp = m_model.isSliderPicked(hit.track, hit.param);
			if(!m_clickOnUp)
				m_model.clickSlider(hit.track, hit.param, false);
			m_gesture = Gesture::Slider;
			if(m_machineCheck)
				m_machineCheck->restored.undone = false;	// a setting changed from here on stays
			beginEdit(m_model.sliderPlan(hit.track, hit.param));
			m_model.setHover(hit);
			break;
		case HitKind::Lane:
			m_gesture = Gesture::Lane;
			beginEdit(m_model.lanePlan(hit.track, hit.step, hit.param));
			m_model.setHover(hit);
			break;
		case HitKind::None:
			// Beside the pages' sliders: the picked sliders are dropped. On the step numbers, under the tracks or
			// anywhere else empty in the timeline: the picked trigs, and a drag sweeps from there.
			if(x >= m_model.timelineWidth())
			{
				if(y >= m_model.rowsTop() && !m_model.pickedSliders().empty())
				{
					m_model.clearSliders();
					repaint();
				}
				return;
			}
			if(y < Model::g_topBar || !m_model.hasView())
				return;
			m_gesture = Gesture::Sweep;
			m_sweepBase = add || range ? m_model.picked() : std::vector<Model::Trig>{};
			if(!add && !range)
				m_model.clearSelection();
			break;
		}
		// Not stopped here: RmlUi looks for a double click only on a mousedown that went on propagating.
		repaint();
	}

	void SequencerView::beginEdit(std::vector<Model::PlanRow> _plan)
	{
		m_plan = std::move(_plan);
		m_sent.clear();
		for(const auto& row : m_plan)
			m_sent.push_back(row.kit >= 0 ? std::vector<int>{row.kit} : row.start);
	}

	void SequencerView::applyEdit(const int _delta)
	{
		for(size_t i = 0; i < m_plan.size(); ++i)
		{
			const auto& row = m_plan[i];
			auto& sent = m_sent[i];
			if(row.kit >= 0)
			{
				const auto v = std::clamp(row.kit + _delta, 0, static_cast<int>(Model::g_maxValue));
				if(v != sent[0] && m_setKit)
				{
					m_model.recordKit(row.track, row.param, v);
					m_setKit(row.track, row.param, v);
					sent[0] = v;
				}
				continue;
			}
			for(size_t k = 0; k < row.steps.size(); ++k)
			{
				const auto v = std::clamp(row.start[k] + _delta, 0, static_cast<int>(Model::g_maxValue));
				// A trig's first lock is sent even at its own value, so the lane shows it as locked.
				if(v == sent[k] && m_model.lock(row.track, row.steps[k], row.param))
					continue;
				if(const auto edit = m_model.lockEdit(row.track, row.steps[k], row.param, v))
				{
					submit(*edit);
					sent[k] = v;
				}
			}
		}
	}

	void SequencerView::onDrag(Rml::Event& _event)
	{
		float x, y;
		if(m_gesture == Gesture::None || !pointerToBoard(_event, x, y))
			return;
		_event.StopPropagation();
		const auto fine = juceRmlUi::helper::getKeyModShift(_event);

		switch(m_gesture)
		{
		case Gesture::Sweep:
			if(!m_moved && std::hypot(x - m_downX, y - m_downY) < 4.0f)
				return;
			m_moved = true;
			// Kept to the rows: over the step numbers it takes no track scrolled away under them.
			m_model.sweep({m_downX, std::max(m_downY, m_model.rowsTop()), x, std::max(y, m_model.rowsTop())}, m_sweepBase);
			repaint();
			break;
		case Gesture::Slider:
		{
			// Across, the slider's width is the whole range.
			const auto delta = (x - m_downX) / Model::g_sliderWidth * Model::g_maxValue / (fine ? 4.0f : 1.0f);
			if(!m_moved && std::abs(x - m_downX) < 2.0f)
				return;
			m_moved = true;
			applyEdit(static_cast<int>(std::lround(delta)));
			break;
		}
		case Gesture::Lane:
		{
			const auto delta = (m_downY - y) / m_model.laneTravel() * Model::g_maxValue / (fine ? 4.0f : 1.0f);
			if(!m_moved && std::abs(m_downY - y) < 2.0f)
				return;
			m_moved = true;
			applyEdit(static_cast<int>(std::lround(delta)));
			break;
		}
		case Gesture::Note:
		{
			// Up and down the notes follow the pointer, a semitone at a time; across, whole steps, as a trig is moved,
			// once the button comes up.
			const auto across = x - m_downX;
			const auto sideways = std::abs(across) >= 6.0f;
			if(!m_moved && std::abs(m_downY - y) < 2.0f && !sideways)
				return;
			m_moved = true;
			auto steps = sideways ? static_cast<int>(std::lround(across / m_model.stepWidth())) : 0;
			auto tracks = 0;
			m_model.clampMove(tracks, steps);
			m_move = {tracks, steps, false};
			m_model.setMovePreview(steps ? std::optional<Model::MovePreview>(m_move) : std::nullopt);
			const auto delta = static_cast<int>(std::lround((m_downY - y) / Model::g_semitone));
			for(auto& move : m_noteMoves)
			{
				const auto n = std::clamp(move.start + delta, 0, 127);
				if(n == move.sent)
					continue;
				submit(m_model.noteEdit(move.trig.track, move.trig.step, n));
				move.sent = n;
			}
			if(m_downHit.kind == HitKind::Note)
			{
				auto hot = m_downHit;
				hot.param = std::clamp(m_model.note(hot.track, hot.step) >= 0 ? m_downHit.param + delta : hot.param, 0, 127);
				m_model.setHover(hot);
			}
			repaint();
			break;
		}
		case Gesture::Move:
		{
			if(!m_moved && std::hypot(x - m_downX, y - m_downY) < 4.0f)
				return;
			m_moved = true;
			// Whole steps across; whole tracks to the track under the pointer. Alt copies, as in Live.
			auto steps = static_cast<int>(std::lround((x - m_downX) / m_model.stepWidth()));
			auto tracks = m_move.tracks;
			const auto over = m_model.hitTest(x, y);
			if(over.track >= 0 && over.kind != HitKind::MenuInside && over.kind != HitKind::MenuOutside)
				tracks = over.track - m_downHit.track;
			m_model.clampMove(tracks, steps);
			m_move = {tracks, steps, juceRmlUi::helper::getKeyModAlt(_event)};
			m_model.setMovePreview(m_move);
			repaint();
			break;
		}
		case Gesture::Mark:
			markTo(static_cast<int>(m_model.stepAt(x)));
			break;
		case Gesture::Value:
		{
			// Swing a percent, accent a level, the tempo a bpm per step; shift, a tenth of a bpm.
			const auto perStep = Model::g_lengthDrag * (fine && m_valueKind != HitKind::Tempo ? 4.0f : 1.0f);
			auto delta = static_cast<int>(std::lround((m_downY - y) / perStep));
			if(m_valueKind == HitKind::Tempo && !fine)
				delta *= 10;
			const auto value = m_valueKind == HitKind::Swing ? std::clamp(m_valueStart + delta, 50, 80)
				: m_valueKind == HitKind::Accent ? std::clamp(m_valueStart + delta, 0, 15)
				: std::clamp(m_valueStart + delta, 300, 3000);
			if(value == m_valueSent)
				break;
			m_valueSent = value;
			if(m_valueKind == HitKind::Swing)
				send(m_model.swingEdit(value));
			else if(m_valueKind == HitKind::Accent)
				send(m_model.accentEdit(value));
			else if(m_setTempo)
				m_setTempo((value * 24 + 5) / 10);
			repaint();
			break;
		}
		case Gesture::Length:
		{
			const auto perStep = Model::g_lengthDrag * (fine ? 4.0f : 1.0f);
			const auto delta = static_cast<int>(std::lround((m_downY - y) / perStep));
			const auto edit = m_model.lengthEdit(m_lengthStart + delta);
			if(edit.value == m_lengthSent)
				break;
			submit(edit);
			m_lengthSent = edit.value;
			repaint();
			break;
		}
		case Gesture::Transport:
		case Gesture::None:
			break;
		}
	}

	void SequencerView::onMouseUp(const bool _commit)
	{
		const auto gesture = m_gesture;
		m_gesture = Gesture::None;
		// Only the click just ended can have made a trig the next press double-clicks.
		if(_commit && gesture != Gesture::None)
			m_made = {};
		const auto typeOnUp = std::exchange(m_typeOnUp, HitKind::None);
		const auto unmoved = (gesture == Gesture::Value && m_valueSent == m_valueStart)
			|| (gesture == Gesture::Length && m_lengthSent == m_lengthStart);
		switch(gesture)
		{
		case Gesture::Mark:
			m_markTrack = -1;
			repaint();
			break;
		case Gesture::Value:
			m_valueKind = HitKind::None;
			repaint();
			break;
		case Gesture::Move:
			m_model.setMovePreview({});
			if(m_moved && _commit)
				submitAll(m_model.moveEdits(m_move.tracks, m_move.steps, m_move.copy));
			else if(_commit)
				m_model.clickCell(m_downHit.track, m_downHit.step, m_downAdd, m_downRange);
			repaint();
			break;
		case Gesture::Transport:
			if(m_press)
				m_press(m_transport, false);
			break;
		case Gesture::Sweep:
			if(m_moved)
				m_model.endSweep();
			else if(m_downHit.kind == HitKind::None)
				break;
			else if(_commit && m_downHit.kind == HitKind::Note)
			{
				// Off the notes, a click puts the step's note there, with a trig if it has none. As for a trig, nothing
				// is picked after it.
				if(!m_downRange)
				{
					submit(m_model.noteEdit(m_downHit.track, m_downHit.step, m_downHit.param));
					made(m_downHit.track, m_downHit.step, m_downAdd);
				}
			}
			else if(_commit && !m_downRange && !m_model.trig(m_downHit.track, m_downHit.step))
			{
				// On an empty step, a click makes a trig. The sliders go on turning the kit until a click of its own picks it.
				submit(m_model.trigEdit(m_downHit.track, m_downHit.step, true));
				made(m_downHit.track, m_downHit.step, m_downAdd);
			}
			else if(_commit)
				m_model.clickCell(m_downHit.track, m_downHit.step, m_downAdd, m_downRange);
			repaint();
			break;
		case Gesture::Note:
			m_model.setMovePreview({});
			if(!m_moved && _commit && m_clickOnUp)
				m_model.clickCell(m_downHit.track, m_downHit.step, m_downAdd, m_downRange);
			else if(m_moved && _commit && m_move.steps)
			{
				// The machine may not have shown the last note sent yet: the move takes the notes as sent.
				for(const auto& move : m_noteMoves)
					m_model.expectNote(move.trig.track, move.trig.step, move.sent);
				submitAll(m_model.moveEdits(0, m_move.steps, false));
			}
			m_noteMoves.clear();
			m_clickOnUp = false;
			m_model.setHover({});
			repaint();
			break;
		case Gesture::Slider:
			if(!m_moved && _commit && m_clickOnUp)
				m_model.clickSlider(m_downHit.track, m_downHit.param, false);
			m_clickOnUp = false;
			[[fallthrough]];
		case Gesture::Lane:
			m_plan.clear();
			m_sent.clear();
			m_model.setHover({});
			repaint();
			break;
		case Gesture::Length:
			m_model.setHover({});
			repaint();
			break;
		case Gesture::None:
			break;
		}
		// Whatever the gesture sent is one step to undo.
		m_model.endChange();
		if(_commit && unmoved && typeOnUp != HitKind::None)
			beginTyping(typeOnUp);
	}

	void SequencerView::onDoubleClick(Rml::Event& _event)
	{
		float x, y;
		if(!pointerToBoard(_event, x, y))
			return;
		const auto hit = m_model.hitTest(x, y);
		const auto add = juceRmlUi::helper::getKeyModCtrl(_event) || juceRmlUi::helper::getKeyModCommand(_event);
		switch(hit.kind)
		{
		case HitKind::Length:
		case HitKind::Swing:
		case HitKind::Accent:
		case HitKind::Tempo:
			// Typing starts when the button comes up, unless this press drags the value: so the event goes on, as
			// RmlUi starts a drag only from a press that went on propagating.
			m_typeOnUp = hit.kind;
			return;
		case HitKind::Cell:
			// Takes a trig away; the one the double click's first click made stays and is picked, shown by the machine or not.
			if(madeJustNow(hit.track, hit.step))
			{
				m_model.pickMade(hit.track, hit.step, add);
				break;
			}
			if(m_model.trig(hit.track, hit.step))
				submit(m_model.trigEdit(hit.track, hit.step, false));
			else
			{
				submit(m_model.trigEdit(hit.track, hit.step, true));
				made(hit.track, hit.step, false);
			}
			break;
		case HitKind::Note:
			// On a note, takes its trig away; elsewhere, puts the step's note there, with a trig if it has none.
			if(madeJustNow(hit.track, hit.step))
			{
				m_model.pickMade(hit.track, hit.step, add);
				break;
			}
			if(m_model.note(hit.track, hit.step) == hit.param)
				submit(m_model.trigEdit(hit.track, hit.step, false));
			else
			{
				submit(m_model.noteEdit(hit.track, hit.step, hit.param));
				made(hit.track, hit.step, false);
			}
			break;
		case HitKind::Lane:
			// Clears the lock on the trigs a drag here would move.
			for(const auto& t : m_model.lanePairs(hit.track, hit.step, hit.param))
				if(const auto edit = m_model.unlockEdit(t.track, t.step, hit.param))
					submit(*edit);
			break;
		case HitKind::Slider:
			// Clears the lock on the selected trigs of each slider a drag here would move.
			for(const auto& [t, param] : m_model.sliderUnlocks(hit.track, hit.param))
				if(const auto edit = m_model.unlockEdit(t.track, t.step, param))
					submit(*edit);
			break;
		default:
			return;
		}
		m_model.endChange();
		// The button coming up ends the double click, not a click of its own.
		m_gesture = Gesture::None;
		m_plan.clear();
		m_sent.clear();
		m_noteMoves.clear();
		m_clickOnUp = false;
		_event.StopPropagation();
	}

	void SequencerView::made(const int _track, const int _step, const bool _add)
	{
		// With Cmd it joins what is picked.
		if(_add)
			m_model.pickMade(_track, _step, true);
		else
			m_model.trigMade(_track, _step);
		m_made = {_track, _step, juce::Time::getMillisecondCounterHiRes()};
	}

	bool SequencerView::madeJustNow(const int _track, const int _step) const
	{
		return m_made.track == _track && m_made.step == _step
			&& juce::Time::getMillisecondCounterHiRes() - m_made.at < 600.0;
	}

	void SequencerView::beginTyping(const HitKind _kind)
	{
		m_typing = Typing{_kind, {}};
		m_model.setHover({});
		repaint();
	}

	void SequencerView::endTyping(const bool _keep)
	{
		if(!m_typing)
			return;
		const auto typing = *m_typing;
		m_typing.reset();
		repaint();
		const auto tenths = tenthsOf(typing.text);
		if(!_keep || !tenths || !m_model.hasView())
			return;
		// Each kept to what the machine takes.
		const auto whole = *tenths / 10;
		switch(typing.kind)
		{
		case HitKind::Length:
			submit(m_model.lengthEdit(whole));
			m_model.endChange();
			break;
		case HitKind::Swing:
			send(m_model.swingEdit(whole));
			break;
		case HitKind::Accent:
			send(m_model.accentEdit(whole));
			break;
		case HitKind::Tempo:
			if(m_setTempo)
				m_setTempo((std::clamp(*tenths, 300, 3000) * 24 + 5) / 10);
			break;
		default:
			break;
		}
	}

	void SequencerView::typeKey(Rml::Event& _event)
	{
		// Digits, a point in the tempo, Backspace; Return sets the value, Escape leaves it as it was.
		const auto key = juceRmlUi::helper::getKeyIdentifier(_event);
		if(juceRmlUi::helper::getKeyModCommand(_event) || juceRmlUi::helper::getKeyModCtrl(_event))
			return;
		auto& text = m_typing->text;
		char c = 0;
		if(!juceRmlUi::helper::getKeyModShift(_event))
		{
			if(key >= Rml::Input::KI_0 && key <= Rml::Input::KI_9)
				c = static_cast<char>('0' + (key - Rml::Input::KI_0));
			else if(key >= Rml::Input::KI_NUMPAD0 && key <= Rml::Input::KI_NUMPAD9)
				c = static_cast<char>('0' + (key - Rml::Input::KI_NUMPAD0));
			else if((key == Rml::Input::KI_OEM_PERIOD || key == Rml::Input::KI_DECIMAL)
				&& m_typing->kind == HitKind::Tempo && text.find('.') == std::string::npos)
				c = '.';
		}
		if(c)
		{
			if(text.size() < 6)
				text += c;
			repaint();
		}
		else if(key == Rml::Input::KI_BACK)
		{
			if(!text.empty())
				text.pop_back();
			repaint();
		}
		else if(key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER)
			endTyping(true);
		else if(key == Rml::Input::KI_ESCAPE)
			endTyping(false);
	}

	void SequencerView::submit(const md::RamEdit& _edit)
	{
		m_model.recordEdit(_edit);
		send(_edit);
	}

	void SequencerView::send(const md::RamEdit& _edit)
	{
		// The queue holds a whole pattern's worth; full, it drops the edit, and the published pattern shows what landed.
		if(const auto bridge = m_bridge.lock())
			(void)bridge->submit(_edit);
	}

	void SequencerView::markTo(const int _step)
	{
		if(m_markTrack < 0)
			return;
		// Every step from the last one set, so a quick drag leaves none out.
		const auto from = m_markLast < 0 ? _step : m_markLast;
		for(int s = std::min(from, _step); s <= std::max(from, _step); ++s)
		{
			if(s < 0 || s >= m_model.steps() || (m_markSent >> s & 1) || m_model.mark(m_markTrack, s, m_markFlag) == m_markOn)
				continue;
			m_markSent |= 1ull << s;
			submit(m_model.markEdit(m_markTrack, s, m_markFlag, m_markOn));
		}
		m_markLast = _step;
		repaint();
	}

	void SequencerView::submitAll(const std::optional<std::vector<md::RamEdit>>& _edits)
	{
		if(!_edits)
		{
			m_lockFlash = true;
			m_lockFlashUntil = juce::Time::getMillisecondCounterHiRes() + 1200.0;
		}
		else
		{
			for(const auto& edit : *_edits)
				submit(edit);
		}
		m_model.endChange();
		repaint();
	}

	void SequencerView::putMachine(Model::MachineRestore&& _machine)
	{
		// The settings go right behind the machine, so nothing plays with the ones it comes with.
		if(m_assignMachine)
			m_assignMachine(_machine.track, _machine.machine);
		if(m_sendKit && !_machine.sets.empty())
			m_sendKit(_machine.sets);
		m_machineCheck = MachineCheck{std::move(_machine), m_now, m_now + g_machineTimeoutMilliseconds, 0};
	}

	void SequencerView::checkMachine(const double _now)
	{
		auto& check = *m_machineCheck;
		if(m_model.machineId(check.restored.track) != check.restored.machine)
		{
			if(_now >= check.until)
				m_machineCheck.reset();
			return;
		}
		if(_now - check.sentAt < g_kitSettleMilliseconds)
			return;
		if(m_sendKit && check.passes < g_kitRepairs)
		{
			if(const auto repairs = m_model.kitRepairs(check.restored); !repairs.empty())
			{
				m_sendKit(repairs);
				check.sentAt = _now;
				++check.passes;
				return;
			}
		}
		m_machineCheck.reset();
		if(m_kitMoved)
			m_kitMoved(m_model.view().kit);
	}

	void SequencerView::applyRestore(const Model::Restore& _restore)
	{
		m_made = {};	// taken away again, a click makes it anew
		// As for a slider.
		if(m_machineCheck && !_restore.kits.empty())
			m_machineCheck->restored.undone = false;
		if(_restore.machine)
			putMachine(Model::MachineRestore(*_restore.machine));
		for(const auto& edit : _restore.edits)
			send(edit);
		for(const auto& k : _restore.kits)
			if(m_setKit)
				m_setKit(k.track, k.param, k.value);
		repaint();
	}

	void SequencerView::onKeyDown(Rml::Event& _event)
	{
		// Cmd+Z undoes, Cmd+Shift+Z redoes (Ctrl on Windows and Linux, where Ctrl+Y redoes too). Cmd+C, X and V copy,
		// cut and paste the selected trigs; Delete or Backspace takes them away. Escape drops the picked trigs and
		// sliders.
		if(!m_open)
			return;
		// A field being typed into takes every key.
		if(m_typing)
		{
			typeKey(_event);
			_event.StopPropagation();
			return;
		}
		if(m_gesture != Gesture::None || m_model.menuOpen())
			return;
		const auto key = juceRmlUi::helper::getKeyIdentifier(_event);
		const auto command = juceRmlUi::helper::getKeyModCommand(_event) || juceRmlUi::helper::getKeyModCtrl(_event);
		if(command && (key == Rml::Input::KI_Z || key == Rml::Input::KI_Y))
		{
			const auto redo = key == Rml::Input::KI_Y || juceRmlUi::helper::getKeyModShift(_event);
			applyRestore(redo ? m_model.redo() : m_model.undo());
		}
		else if(command && key == Rml::Input::KI_C)
		{
			m_model.copySelection();
			repaint();
		}
		else if(command && key == Rml::Input::KI_X)
		{
			if(m_model.copySelection())
				submitAll(m_model.deleteEdits());
		}
		else if(command && key == Rml::Input::KI_V)
			submitAll(m_model.pasteEdits());
		else if(!command && (key == Rml::Input::KI_DELETE || key == Rml::Input::KI_BACK) && !m_model.picked().empty())
			submitAll(m_model.deleteEdits());
		else if(!command && key == Rml::Input::KI_ESCAPE && (!m_model.picked().empty() || !m_model.pickedSliders().empty()))
		{
			m_model.clearSelection();
			m_model.clearSliders();
			repaint();
		}
		else
			return;
		_event.StopPropagation();
	}
}
