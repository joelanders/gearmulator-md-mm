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

		// A launch triangle, pointing right, _h tall.
		void triangle(juce::Graphics& _g, const float _cx, const float _cy, const float _h)
		{
			juce::Path p;
			p.addTriangle(_cx - _h * 0.35f, _cy - _h / 2, _cx - _h * 0.35f, _cy + _h / 2, _cx + _h * 0.5f, _cy);
			_g.fillPath(p);
		}

		// The button that opens a track's choice of lanes and pages: two sliders.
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
		constexpr uint32_t g_sliderFillHot = 0x484e57;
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
		constexpr double g_muteTimeoutMilliseconds = 1000.0;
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
		if(const auto bridge = m_bridge.lock())
			bridge->watchPattern(md::RamBridge::g_watchNone);
	}

	void SequencerView::setOpen(const bool _open)
	{
		if(!_open)
		{
			onMouseUp(false);
			m_model.closeMenu();
			m_model.closePatterns();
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
			m_lastClockChange = _nowMilliseconds;
		}
		const bool playing = _nowMilliseconds - m_lastClockChange < g_playingTimeoutMilliseconds;
		const auto before = m_model.playStep();
		m_model.setStep(play.step, playing);
		changed |= m_model.playStep() != before;

		// Only the pattern shown: just after another is chosen the bridge still has the last one.
		if(_bridge->latestPattern(m_latest) && m_latest.block != m_lastBlock && m_model.wants(m_latest))
		{
			m_lastBlock = m_latest.block;
			if(!sameContent(m_latest, m_model.view()))
			{
				m_model.setView(m_latest);
				changed = true;
			}
		}

		// Mutes and solos reach the machine as its own mutes; what it does not take within a second, it keeps.
		if(m_model.hasView())
		{
			const auto machine = m_model.view().mutes;
			if(m_commandedMutes < 0)
				m_commandedMutes = machine;
			const auto wanted = m_model.wantedMutes();
			if(wanted != m_commandedMutes)
			{
				bool sent = true;
				for(int t = 0; t < m_model.tracks(); ++t)
					if((wanted ^ m_commandedMutes) >> t & 1)
						sent = m_setMute && m_setMute(t, (wanted >> t & 1) != 0) && sent;
				m_commandedMutes = wanted;
				m_mutesSentAt = sent ? _nowMilliseconds : -1e9;
			}
			else if(m_model.mutesPending() && _nowMilliseconds - m_mutesSentAt > g_muteTimeoutMilliseconds)
			{
				m_model.settleMutes();
				changed = true;
			}
			if(!m_model.mutesPending())
				m_commandedMutes = machine;
		}
		if(m_lockFlash && juce::Time::getMillisecondCounterHiRes() >= m_lockFlashUntil)
		{
			m_lockFlash = false;
			changed = true;
		}
		if(changed)
			repaint();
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
		paintMachines(_g);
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

		// Song and pattern: only the pattern view exists so far.
		const auto tx = m.tabsX();
		_g.setColour(rgb(g_well));
		_g.fillRoundedRectangle(tx, 10.0f, 118.0f, 24.0f, 4.0f);
		text(_g, "Song", {tx + 2, 12, 48, 20}, 13.0f, rgb(g_off), juce::Justification::centred);
		_g.setColour(rgb(g_tabOn));
		_g.fillRoundedRectangle(tx + 52, 12.0f, 64.0f, 20.0f, 3.0f);
		text(_g, "Pattern", {tx + 52, 12, 64, 20}, 13.0f, rgb(g_bright), juce::Justification::centred);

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

		// The lock budget.
		if(m.hasView())
		{
			const auto used = m.lockCount();
			const auto limit = m.lockLimit();
			textAt(_g, std::to_string(used) + " of " + std::to_string(limit) + " locks", panel.getX() - 16.0f,
				Model::g_topBar / 2 + 4.0f, 11.5f,
				rgb(used >= limit || m_lockFlash ? g_full : used > limit - 8 ? g_bright : g_dim), Align::Right);
		}
	}

	void SequencerView::paintRuler(juce::Graphics& _g) const
	{
		// The row for every track: its arrow opens or closes them all, its sliders icon chooses lanes for all and
		// its toggles show pages on all. Then step numbers.
		const auto& m = m_model;
		const auto& hover = m.hover();
		const auto baseline = Model::g_topBar + 18.7f;
		const auto cy = Model::g_topBar + Model::g_ruler / 2;
		const auto hot = [&](const HitKind _kind) { return hover.kind == _kind && hover.track < 0; };
		_g.setColour(rgb(hot(HitKind::Fold) ? g_bright : m.allOpen() ? g_soft : g_dim));
		chevron(_g, 8.0f, cy, m.allOpen());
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
		paintPageToggles(_g, -1);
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
		_g.setColour(juce::Colours::white.withAlpha(0.03f));
		for(const auto t : m.linked())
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

		// Tracks: arrow, number, machine, trig cells (in the track's colour while selected), and the choice's sliders.
		for(int t = 0; t < m.tracks(); ++t)
		{
			const auto yt = m.rowTop(t);
			if(yt > m.height() || m.trackBottom(t) < m.rowsTop())
				continue;
			const auto cy = yt + rh / 2;
			const auto linked = m.isLinked(t);
			const auto colour = rgb(m.trackColour(t));
			const auto open = m.trackView(t).open;
			const auto mine = hover.track == t && hover.kind != HitKind::MenuInside && hover.kind != HitKind::MenuToggle;
			const auto nameHot = mine && (hover.kind == HitKind::Name || hover.kind == HitKind::Cell);
			const auto rowHot = mine && (nameHot || hover.kind == HitKind::Fold || hover.kind == HitKind::Choice);
			const auto choiceHot = (mine && hover.kind == HitKind::Choice)
				|| std::find(menuTracks.begin(), menuTracks.end(), t) != menuTracks.end();

			const auto silent = m.silent(t);
			_g.setColour(rgb(mine && hover.kind == HitKind::Fold ? g_bright : open ? g_soft : g_dim));
			chevron(_g, 8.0f, cy, open);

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

			paintPageToggles(_g, t);
			if(open || rowHot || choiceHot)
			{
				_g.setColour(rgb(choiceHot ? g_bright : g_dim));
				sliders(_g, m.choiceX(), cy);
			}
			textAt(_g, std::to_string(t + 1), 15.0f, cy + 3.8f, 10.5f, rgb(g_dim));
			// Long machine names (SWAVE-PULS) get a smaller size rather than an ellipsis.
			const auto name = utf8(m.trackName(t));
			auto size = 12.0f;
			while(size > 9.0f && juce::Font(size).getStringWidthFloat(name) > x0 - 47)
				size -= 0.5f;
			// The machines open from the arrow after the name, shown with the row's other controls.
			const auto machinesHere = m.machinesTrack() == t;
			const auto arrowHot = mine && hover.kind == HitKind::Machine;
			if(open || rowHot || machinesHere || arrowHot)
			{
				const auto a = m.machineArrow(t);
				_g.setColour(rgb(arrowHot || machinesHere ? g_bright : g_dim));
				chevron(_g, a.x + a.w / 2, a.y + a.h / 2, true);
			}
			// A silent track's name and trigs are dimmed.
			const auto nameColour = linked ? colour : rgb(nameHot ? g_bright : g_soft);
			textAt(_g, m.trackName(t), 30.0f, cy + 4.3f, size, silent ? nameColour.withMultipliedAlpha(0.45f) : nameColour);

			// Trig cells: grey, or in the track's colour while the track is selected, a selected trig brighter and
			// outlined. A dot marks a lock. While the track's mark rows are hidden its accents, slides and swings
			// show on the cells as they play: accent a bar along the top, slide one along the bottom that runs on
			// to the next step (the locks slide to the next ones), swing a slanted stroke at the left (the step leans
			// late). A mark that changes nothing is left off: accents at accent 0, swings at swing 50%. On the MM a
			// trig that starts only some of amp, filter and LFO, or none, is hollow; its rows show which.
			const auto marksHidden = !m.showsPage(t, m.marksGroup());
			const auto accents = m.accent() > 0;
			const auto swings = m.swing() > 50;
			for(int s = 0; s < steps; ++s)
			{
				if(!m.trig(t, s))
					continue;
				const auto r = rect(m.trigRect(t, s));
				const auto picked = m.isPicked(t, s);
				const auto partial = m.partial(t, s);
				const auto radius = std::min(3.0f, r.getWidth() / 2);
				const auto dim = silent ? 0.4f : 1.0f;
				const auto fill = linked ? colour.withAlpha((picked ? 0.9f : 0.55f) * dim) : rgb(g_grey, 0.32f * dim);
				if(partial)
				{
					_g.setColour(fill.withMultipliedAlpha(picked ? 0.4f : 0.25f));
					_g.fillRoundedRectangle(r, radius);
					_g.setColour(linked ? fill : rgb(g_grey, 0.6f * dim));
					_g.drawRoundedRectangle(r.reduced(0.6f), radius, 1.2f);
				}
				else
				{
					_g.setColour(fill);
					_g.fillRoundedRectangle(r, radius);
				}
				// Marks in light ink, dark on a selected trig's bright fill.
				const auto ink = linked && picked && !partial ? rgb(g_onText, 0.75f * dim) : rgb(0xe8eaed, 0.8f * dim);
				_g.setColour(ink);
				if(m.locked(t, s))
				{
					const auto dot = std::min(2.2f, r.getWidth() / 2 - 1.5f);
					if(dot >= 1.0f)
						circle(_g, r.getWidth() > 12.0f ? r.getRight() - 6.0f : r.getCentreX(), r.getCentreY(), dot);
				}
				if(marksHidden && r.getWidth() > 6.0f)
				{
					constexpr float bar = 2.0f;
					constexpr float inset = 2.0f;
					for(int k = 0; k < m.markRows(); ++k)
					{
						const auto flag = m.markFlag(k);
						if(!m.mark(t, s, flag))
							continue;
						switch(flag)
						{
						case Model::Mark::Accent:
							if(accents)
								_g.fillRect(r.getX() + inset, r.getY() + inset, r.getWidth() - 2 * inset, bar);
							break;
						case Model::Mark::Slide:
						{
							const auto end = s + 1 < steps ? m.stepX(s + 1) + 1.0f : r.getRight() - inset;
							_g.fillRect(r.getX() + inset, r.getBottom() - inset - bar, end - r.getX() - inset, bar);
							break;
						}
						case Model::Mark::Swing:
						{
							if(!swings)
								break;
							// Kept inside a narrow cell: the lean shrinks with the room.
							const auto x = r.getX() + inset + 0.8f;
							const auto lean = std::clamp(r.getWidth() - 2 * inset - 2.4f, 0.0f, 3.5f);
							juce::Path p;
							p.startNewSubPath(x, r.getBottom() - inset - 1.0f);
							p.lineTo(x + lean, r.getY() + inset + 1.0f);
							stroke(_g, p, 1.6f);
							break;
						}
						default:	// the MM trig's parts: the cell is hollow without all three
							break;
						}
					}
				}
				if(picked)
				{
					_g.setColour(colour);
					_g.drawRoundedRectangle(r.reduced(0.6f), radius, 1.25f);
				}
			}
		}

		// Where a paste goes, once there is something to paste; and where a moved selection would land.
		if(const auto& c = m.cursor(); c && m.hasClipboard() && !m.movePreview())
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

	void SequencerView::paintPageToggles(juce::Graphics& _g, const int _track) const
	{
		// A letter per group, lit where the page shows, dimmed where not; none where the machine has nothing in the
		// group. The ruler's show what every track shows: lit where all do, half lit where some do.
		const auto& m = m_model;
		const auto& hover = m.hover();
		const auto groups = m.groups();
		for(int g = 0; g <= m.marksGroup(); ++g)
		{
			const auto r = rect(m.pageToggleRect(_track, g));
			auto has = false;
			for(int t = 0; t < m.tracks() && !has; ++t)
				has = (_track < 0 || t == _track) && m.hasGroup(t, g);
			const auto on = has && m.showsPage(_track, g);
			const auto some = has && !on && _track < 0 && m.showsPageSomewhere(g);
			const auto hot = has && hover.kind == HitKind::Page && hover.track == _track && hover.group == g;
			_g.setColour(rgb(on ? 0x5a616b : some ? 0x3e434b : g_button, has ? 1.0f : 0.4f));
			_g.fillRoundedRectangle(r, 1.5f);
			const auto ink = rgb(on ? g_white : hot ? g_bright : some ? g_label : g_faint);
			if(has && g == m.marksGroup())
			{
				// The mark rows' toggle: the rows it shows in small, three steps of each, unlike the mute button's M.
				_g.setColour(ink);
				const auto rows = m.markRows();
				const auto pitch = std::min(2.2f, 7.2f / static_cast<float>(rows - 1));
				constexpr float dot = 1.3f;
				const auto x0 = r.getCentreX() - pitch - dot / 2;
				const auto y0 = r.getCentreY() - pitch * static_cast<float>(rows - 1) / 2 - dot / 2;
				for(int k = 0; k < rows; ++k)
					for(int c = 0; c < 3; ++c)
						_g.fillRect(x0 + pitch * static_cast<float>(c), y0 + pitch * static_cast<float>(k), dot, dot);
			}
			else if(has)
				textAt(_g, Model::pageLetter(groups[static_cast<size_t>(g)].name), r.getCentreX(),
					r.getBottom() - std::max(1.5f, (r.getHeight() - 6.0f) / 2), std::min(7.5f, r.getHeight()), ink,
					Align::Centre);
		}
	}

	void SequencerView::paintValueBoxes(juce::Graphics& _g) const
	{
		// The pattern's speed (a click takes the next), swing and accent, and the tempo: a drag up or down sets them.
		const auto& m = m_model;
		if(!m.hasView())
			return;
		const auto& hover = m.hover();
		const auto box = [&](const Model::Rect& _r, const HitKind _kind, const std::string& _text)
		{
			if(_r.w <= 0)
				return;
			const auto hot = hover.kind == _kind || (m_gesture == Gesture::Value && m_valueKind == _kind);
			_g.setColour(rgb(hot ? g_tabOn : g_well));
			_g.fillRoundedRectangle(rect(_r), 4.0f);
			text(_g, _text, rect(_r), 12.5f, rgb(hot ? g_bright : g_text), juce::Justification::centred);
		};
		const auto dragging = [&](const HitKind _kind, const int _value)
		{
			return m_gesture == Gesture::Value && m_valueKind == _kind ? m_valueSent : _value;
		};
		box(m.speedBox(), HitKind::Speed, Model::speedName(m.speed()));
		box(m.swingBox(), HitKind::Swing, "Swing " + std::to_string(dragging(HitKind::Swing, m.swing())) + "%");
		box(m.accentBox(), HitKind::Accent, "Accent " + std::to_string(dragging(HitKind::Accent, m.accent())));
		// The tempo in tenths of a bpm while dragged; the machine keeps it in 24ths.
		const auto tenths = m_gesture == Gesture::Value && m_valueKind == HitKind::Tempo ? m_valueSent
			: (m.tempo() * 10 + 12) / 24;
		if(m.tempo() > 0)
			box(m.tempoBox(), HitKind::Tempo, std::to_string(tenths / 10) + '.' + std::to_string(tenths % 10) + " bpm");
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
		// An open track's marks: a row of steps for each, lit in the track's colour; on the MD, with its switch on, in
		// grey, the pattern's steps that play for every track.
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
						_g.setColour(all ? rgb(g_soft, 0.8f) : rgb(m.trackColour(t), 0.85f));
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

			// Its pages, in the column on the right.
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
		// A slider after Dear ImGui's: a flat well filled from its start (from its middle for bipolar values) to the
		// value, the parameter's name at its left and the value at its right. Over selected trigs it shows their
		// values, filled from the lowest to the highest where they differ, in the track's colour where one is locked.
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
			_g.setColour(st.selected ? (st.locked ? colour.withAlpha(0.62f) : rgb(g_grey, 0.4f))
				: rgb(_hot ? g_sliderFillHot : g_sliderFill));
			_g.fillRect(juce::Rectangle<float>::leftTopRightBottom(from, r.getY(), to, r.getBottom()));
		}

		// The value, then the name in the room left; a long name gets a smaller size, then an ellipsis.
		constexpr auto size = 9.5f;
		const auto value = st.lo >= 0 ? m.rangeText(_param, st.lo, st.hi) : std::string();
		const auto inner = r.reduced(4.0f, 0.0f);
		text(_g, value, inner, size, rgb(st.selected && !st.locked ? g_soft : g_bright), juce::Justification::centredRight);
		const auto name = utf8(m.label(_track, _param));
		const auto room = inner.getWidth() - juce::Font(size).getStringWidthFloat(utf8(value)) - 4.0f;
		auto nameSize = size;
		while(nameSize > 7.5f && juce::Font(nameSize).getStringWidthFloat(name) > room)
			nameSize -= 0.5f;
		const auto lit = m.lit(_track, _param) || m.menuLit(_track);
		text(_g, m.label(_track, _param), inner.withWidth(std::max(0.0f, room)), nameSize,
			rgb(lit || _hot ? g_bright : g_label));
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
		// A row toggles as a whole; its icon on the right shows whether the lane is shown.
		const auto toggle = [&](const Model::Rect& _row, const bool _on, const bool _hot)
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
			laneIcon(_g, r.x + (r.w - 12.0f) / 2, r.y + (r.h - 12.0f) / 2);
		};

		const auto groups = m.groups();
		for(const auto& column : m.menuColumns())
		{
			const auto& h = column.heading;
			textAt(_g, groups[static_cast<size_t>(column.group)].name, h.row.x + 6.0f, h.row.y + 14.0f, 10.5f,
				rgb(g_caption));
			for(const auto& item : column.items)
			{
				const auto hot = rowHot(item.param);
				const auto on = m.menuShows(item.param);
				toggle(item.row, on, hot);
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

		// The length: a drag up or down sets it.
		if(m.hasView())
		{
			const auto box = rect(m.lengthBox());
			const auto hot = hover.kind == HitKind::Length;
			_g.setColour(rgb(hot ? g_tabOn : g_well));
			_g.fillRoundedRectangle(box, 4.0f);
			const auto length = m_gesture == Gesture::Length ? m_lengthSent : m.steps();
			text(_g, std::to_string(length) + " steps", box, 12.5f, rgb(hot ? g_bright : g_text),
				juce::Justification::centred);
		}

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
		if(!m_canvas || m_model.menuOpen() || m_model.patternsOpen() || m_gesture != Gesture::None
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
		if(juceRmlUi::helper::getMouseButton(_event) != juceRmlUi::MouseButton::Left
			|| juceRmlUi::helper::isContextMenu(_event))
			return;
		float x, y;
		if(!pointerToBoard(_event, x, y))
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
			m_model.closeMachines();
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
		case HitKind::MenuInside:
			break;
		case HitKind::PlayButton:
			m_transport = m_model.playing() ? md::PanelControl::Stop : md::PanelControl::Play;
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
		case HitKind::Fold:
			m_model.toggleTrack(hit.track, alt);
			break;
		case HitKind::Choice:
			m_model.openMenu(hit.track, hit.bottom, true);
			m_model.setHover({});
			break;
		case HitKind::Name:
			m_model.clickName(hit.track, add);
			break;
		case HitKind::Page:
			m_model.togglePage(hit.track, hit.group);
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
			m_noteMoves.clear();
			for(const auto& p : m_model.picked())
				if(const auto n = m_model.note(p.track, p.step); n >= 0)
					m_noteMoves.push_back({p, n, n});
			m_gesture = Gesture::Note;
			m_model.setHover(hit);
			break;
		case HitKind::Speed:
			send(m_model.speedEdit((m_model.speed() + 1) % m_model.speeds()));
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
			if(m_assignMachine && hit.param != m_model.machineId(hit.track))
				m_assignMachine(hit.track, hit.param);
			m_model.closeMachines();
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
			// A click acts when the button comes up. A drag from a selected trig moves the selection; from anywhere
			// else, it sweeps a rectangle.
			if(!add && !range && m_model.isPicked(hit.track, hit.step))
			{
				m_gesture = Gesture::Move;
				m_move = {};
				break;
			}
			m_gesture = Gesture::Sweep;
			m_sweepBase = add || range ? m_model.picked() : std::vector<Model::Trig>{};
			break;
		case HitKind::Slider:
			m_gesture = Gesture::Slider;
			beginEdit(hit.param, m_model.sliderPlan(hit.track, hit.param));
			m_model.setHover(hit);
			break;
		case HitKind::Lane:
			m_gesture = Gesture::Lane;
			beginEdit(hit.param, m_model.lanePlan(hit.track, hit.step, hit.param));
			m_model.setHover(hit);
			break;
		case HitKind::None:
			return;
		}
		// Not stopped here: RmlUi looks for a double click only on a mousedown that went on propagating.
		repaint();
	}

	void SequencerView::beginEdit(const int _param, std::vector<Model::PlanRow> _plan)
	{
		m_editParam = _param;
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
					m_model.recordKit(row.track, m_editParam, v);
					m_setKit(row.track, m_editParam, v);
					sent[0] = v;
				}
				continue;
			}
			for(size_t k = 0; k < row.steps.size(); ++k)
			{
				const auto v = std::clamp(row.start[k] + _delta, 0, static_cast<int>(Model::g_maxValue));
				// A trig's first lock is sent even at its own value, so the lane shows it as locked.
				if(v == sent[k] && m_model.lock(row.track, row.steps[k], m_editParam))
					continue;
				if(const auto edit = m_model.lockEdit(row.track, row.steps[k], m_editParam, v))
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
			m_model.sweep({m_downX, m_downY, x, y}, m_sweepBase, m_downAdd);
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
			if(!m_moved && std::abs(m_downY - y) < 2.0f)
				return;
			m_moved = true;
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
			else if(_commit && m_downHit.kind == HitKind::Note)
			{
				if(!m_downAdd && !m_downRange)
					m_model.clearSelection();
			}
			else if(_commit)
				m_model.clickCell(m_downHit.track, m_downHit.step, m_downAdd, m_downRange);
			repaint();
			break;
		case Gesture::Note:
			if(!m_moved && _commit && m_clickOnUp)
				m_model.clickCell(m_downHit.track, m_downHit.step, m_downAdd, m_downRange);
			m_noteMoves.clear();
			m_clickOnUp = false;
			m_model.setHover({});
			repaint();
			break;
		case Gesture::Slider:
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
	}

	void SequencerView::onDoubleClick(Rml::Event& _event)
	{
		float x, y;
		if(!pointerToBoard(_event, x, y))
			return;
		const auto hit = m_model.hitTest(x, y);
		switch(hit.kind)
		{
		case HitKind::Cell:
			// Adds a trig, or takes one away.
			submit(m_model.trigEdit(hit.track, hit.step, !m_model.trig(hit.track, hit.step)));
			break;
		case HitKind::Note:
			// On a note, takes its trig away; elsewhere, puts the step's note there, with a trig if it has none.
			if(m_model.note(hit.track, hit.step) == hit.param)
				submit(m_model.trigEdit(hit.track, hit.step, false));
			else
				submit(m_model.noteEdit(hit.track, hit.step, hit.param));
			break;
		case HitKind::Lane:
			// Clears the lock on the trigs a drag here would move.
			for(const auto& t : m_model.lanePairs(hit.track, hit.step, hit.param))
				if(const auto edit = m_model.unlockEdit(t.track, t.step, hit.param))
					submit(*edit);
			break;
		case HitKind::Slider:
			// Clears the lock on the selected trigs of each track the slider reaches.
			for(const auto& t : m_model.sliderUnlocks(hit.track, hit.param))
				if(const auto edit = m_model.unlockEdit(t.track, t.step, hit.param))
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

	void SequencerView::submit(const md::RamEdit& _edit)
	{
		m_model.recordEdit(_edit);
		send(_edit);
	}

	void SequencerView::send(const md::RamEdit& _edit)
	{
		// A full queue drops the edit; the published pattern shows what landed.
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

	void SequencerView::applyRestore(const Model::Restore& _restore)
	{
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
		// cut and paste the selected trigs; Delete or Backspace takes them away.
		if(!m_open || m_gesture != Gesture::None || m_model.menuOpen())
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
		else
			return;
		_event.StopPropagation();
	}
}
