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

		void circle(juce::Graphics& _g, const float _x, const float _y, const float _r)
		{
			_g.fillEllipse(_x - _r, _y - _r, 2 * _r, 2 * _r);
		}

		void ring(juce::Graphics& _g, const float _x, const float _y, const float _r, const float _thickness)
		{
			_g.drawEllipse(_x - _r, _y - _r, 2 * _r, 2 * _r, _thickness);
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
				|| _a.kit.params != _b.kit.params)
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

		// The mockups' palette.
		constexpr uint32_t g_board = 0x141619;
		constexpr uint32_t g_bar = 0x212429;
		constexpr uint32_t g_timeline = 0x111315;
		constexpr uint32_t g_block = 0x22262c;
		constexpr uint32_t g_beat = 0x1c1e22;
		constexpr uint32_t g_moduleBg = 0x181a1e;
		constexpr uint32_t g_edge = 0x0b0c0e;
		constexpr uint32_t g_button = 0x2d3137;
		constexpr uint32_t g_well = 0x17191c;
		constexpr uint32_t g_tabOn = 0x34383f;
		constexpr uint32_t g_rule = 0x24272c;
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
	}

	SequencerView::SequencerView(const md::MachineModel _model, Rml::Element& _body, Press _press, Close _close)
		: m_body(_body)
		, m_model(_model, bodyDp(_body, Rml::PropertyId::Width), bodyDp(_body, Rml::PropertyId::Height))
		, m_press(std::move(_press))
		, m_close(std::move(_close))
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
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Dragend, [this](Rml::Event&) { onMouseUp(); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mouseup, [this](Rml::Event&) { onMouseUp(); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Dblclick, [this](Rml::Event& _e) { onDoubleClick(_e); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mousemove, [this](Rml::Event& _e) { onMouseMove(_e); });
		juceRmlUi::EventListener::Add(m_canvas, Rml::EventId::Mouseout, [this](Rml::Event&) { setHover(-1, -1); });
	}

	SequencerView::~SequencerView()
	{
		if(const auto bridge = m_bridge.lock())
			bridge->watchPattern(md::RamBridge::g_watchNone);
	}

	void SequencerView::setOpen(const bool _open)
	{
		if(!_open)
			onMouseUp();
		m_open = _open;
		if(m_board)
		{
			if(_open)
				m_board->RemoveProperty(Rml::PropertyId::Display);
			else
				m_board->SetProperty(Rml::PropertyId::Display, Rml::Style::Display::None);
		}
		if(const auto bridge = m_bridge.lock())
			bridge->watchPattern(_open ? md::RamBridge::g_watchPlaying : md::RamBridge::g_watchNone);
		repaint();
	}

	void SequencerView::tick(const std::shared_ptr<md::RamBridge>& _bridge, const double _nowMilliseconds)
	{
		m_bridge = _bridge;
		if(!m_open || !_bridge)
			return;

		_bridge->watchPattern(md::RamBridge::g_watchPlaying);
		bool changed = false;

		const auto play = _bridge->latestPlay();
		if(play.clock != m_lastClock)
		{
			m_lastClock = play.clock;
			m_lastClockChange = _nowMilliseconds;
		}
		const bool playing = _nowMilliseconds - m_lastClockChange < g_playingTimeoutMilliseconds;
		const auto before = m_model.playStep();
		m_model.setStep(play.step, playing);
		changed |= m_model.playStep() != before;

		if(_bridge->latestPattern(m_latest) && m_latest.block != m_lastBlock)
		{
			m_lastBlock = m_latest.block;
			if(!sameContent(m_latest, m_model.view()))
			{
				m_model.setView(m_latest);
				changed = true;
			}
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

		juce::Graphics::ScopedSaveState state(_g);
		_g.addTransform(juce::AffineTransform::scale(size.x / m_model.width()));
		_g.fillAll(rgb(g_board));
		paintTopBar(_g);
		paintTimeline(_g);
		paintModule(_g);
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
		if(m.playStep() >= 0)
			_g.fillRect(c.x - 4.5f, c.y - 4.5f, 9.0f, 9.0f);
		else
		{
			juce::Path triangle;
			triangle.addTriangle(c.x - 3.5f, c.y - 5.0f, c.x - 3.5f, c.y + 5.0f, c.x + 5.0f, c.y);
			_g.fillPath(triangle);
		}

		if(m.hasView())
		{
			text(_g, Model::patternName(m.view().pattern), {180, 0, 36, Model::g_topBar}, 13.0f, rgb(g_text),
				juce::Justification::centredLeft, true);
			text(_g, m.kitName(), {220, 0, 150, Model::g_topBar}, 13.0f, rgb(0xaab1bb));
		}

		// Song and pattern: only the pattern view exists so far.
		_g.setColour(rgb(g_well));
		_g.fillRoundedRectangle(384.0f, 10.0f, 118.0f, 24.0f, 4.0f);
		text(_g, "Song", {386, 12, 48, 20}, 13.0f, rgb(g_off), juce::Justification::centred);
		_g.setColour(rgb(g_tabOn));
		_g.fillRoundedRectangle(436.0f, 12.0f, 64.0f, 20.0f, 3.0f);
		text(_g, "Pattern", {436, 12, 64, 20}, 13.0f, rgb(g_bright), juce::Justification::centred);

		const auto panel = rect(m.panelButton());
		_g.setColour(rgb(g_button));
		_g.fillRoundedRectangle(panel, 4.0f);
		text(_g, "Panel", panel, 13.0f, rgb(g_bright), juce::Justification::centred);
	}

	void SequencerView::paintTimeline(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		const auto tw = m.timelineWidth();
		_g.setColour(rgb(g_timeline));
		_g.fillRect(0.0f, Model::g_topBar, tw, m.height() - Model::g_topBar);
		if(!m.hasView())
		{
			text(_g, "Waiting for the machine", {Model::g_gutter, m.rowsTop(), 300, 20}, 13.0f, rgb(g_dim));
			return;
		}

		const auto sel = m.selectedTrack();
		const auto accent = rgb(m.trackColour(sel));
		const auto steps = m.steps();
		const auto x0 = Model::g_gutter;
		const auto xw = m.stepsWidth();
		const auto sw = m.stepWidth();
		const auto rh = m.rowHeight();
		const auto lh = m.laneHeight();
		const auto& lanes = m.lanes();
		const auto top = m.rowsTop();
		const auto bottom = m.rowsBottom();
		const auto selTop = m.rowTop(sel);
		const auto selHeight = rh + static_cast<float>(lanes.size()) * lh;
		const auto playStep = m.playStep();

		// The pattern's block, the selected track's band and its lanes, beats and the playing step.
		_g.setColour(rgb(g_block));
		_g.fillRoundedRectangle(x0 + 1.5f, top, xw - 3.0f, bottom - top, 4.0f);
		_g.setColour(juce::Colours::white.withAlpha(0.025f));
		_g.fillRect(0.0f, selTop, tw, selHeight);
		_g.setColour(juce::Colours::white.withAlpha(0.02f));
		for(size_t i = 0; i < lanes.size(); ++i)
			_g.fillRect(x0, m.laneTop(static_cast<int>(i)) + 1.0f, xw, lh - 2.0f);
		_g.setColour(rgb(g_beat));
		for(int k = 4; k < steps; k += 4)
			_g.fillRect(m.stepX(k) - 0.5f, top, 1.0f, bottom - top);
		if(playStep >= 0 && playStep < steps)
		{
			_g.setColour(juce::Colours::white.withAlpha(0.05f));
			_g.fillRect(m.stepX(playStep), top, sw, bottom - top);
		}

		// Ruler: the lock budget, and step numbers.
		const auto used = m.lockCount();
		const auto limit = m.lockLimit();
		text(_g, std::to_string(used) + " of " + std::to_string(limit) + " locks",
			{12, Model::g_topBar, x0 - 14, Model::g_ruler}, 10.5f,
			rgb(used >= limit ? g_full : used > limit - 8 ? g_bright : g_dim));
		const auto every = sw >= 16.0f ? 1 : sw >= 8.0f ? 2 : 4;
		for(int k = 0; k < steps; ++k)
		{
			if(k % every != 0 && k % 4 != 0)
				continue;
			const auto colour = k == playStep ? 0xffffff : k % 4 == 0 ? 0xaab1bb : g_faint;
			text(_g, std::to_string(k + 1), {m.stepX(k) + sw / 2 - 14, Model::g_topBar + 6, 28, 18}, 10.5f,
				rgb(colour), juce::Justification::centred);
		}

		// Tracks: number, machine, and a cell per trig. Grey for the others, the track's colour for the selected one.
		for(int t = 0; t < m.tracks(); ++t)
		{
			const auto yt = m.rowTop(t);
			const auto selected = t == sel;
			const auto colour = rgb(m.trackColour(t));
			text(_g, std::to_string(t + 1), {12, yt, 18, rh}, 10.5f, rgb(g_dim));
			// Long machine names (SWAVE-PULS) get a smaller size rather than an ellipsis.
			const auto name = utf8(m.trackName(t));
			auto size = rh < 30 ? 12.0f : 13.0f;
			while(size > 10.0f && juce::Font(size).getStringWidthFloat(name) > x0 - 34)
				size -= 0.5f;
			text(_g, m.trackName(t), {30, yt, x0 - 32, rh}, size, selected ? colour : rgb(g_soft));
			for(int s = 0; s < steps; ++s)
			{
				if(!m.trig(t, s))
					continue;
				const auto r = rect(m.trigRect(t, s));
				const auto lockedHere = m.locked(t, s);
				if(selected)
					_g.setColour(colour.withAlpha(m.isSelected(s) ? 0.9f : lockedHere ? 0.6f : 0.38f));
				else
					_g.setColour(rgb(g_grey, 0.32f));
				_g.fillRoundedRectangle(r, std::min(3.0f, r.getWidth() / 2));
				if(lockedHere && !selected && r.getWidth() > 12.0f)
				{
					_g.setColour(rgb(0xe8eaed, 0.75f));
					circle(_g, r.getRight() - 6.0f, yt + std::min(10.0f, rh / 2), 2.2f);
				}
			}
		}
		_g.setColour(accent);
		_g.fillRect(0.0f, selTop, 2.0f, selHeight);

		// The selected trigs are outlined; in the lanes their columns are lit, as a selected time range is in Live.
		for(const auto s : m.selection())
		{
			const auto r = m.trigRect(sel, s);
			_g.setColour(accent);
			_g.drawRoundedRectangle(r.x + 0.6f, r.y + 0.6f, r.w - 1.2f, r.h - 1.2f, 3.0f, 1.25f);
			_g.setColour(juce::Colours::white.withAlpha(0.06f));
			for(size_t i = 0; i < lanes.size(); ++i)
				_g.fillRect(r.x, m.laneTop(static_cast<int>(i)) + 1.0f, r.w, lh - 2.0f);
		}

		// Lock lanes, drawn as automation is in Live but held to the trigs: each trig gets a flat segment across its own
		// cell at the value it plays, in the track's colour where it has a lock and grey where it plays the kit's
		// value. Nothing is drawn between trigs. The segment under the pointer, or being dragged, is thicker and shows
		// its value.
		for(size_t i = 0; i < lanes.size(); ++i)
		{
			const auto lane = static_cast<int>(i);
			const auto param = lanes[i];
			const auto lt = m.laneTop(lane);
			if(lh >= 10.0f)
				text(_g, m.laneLabel(param), {0, lt, x0 - 10, lh}, 10.5f, rgb(g_label), juce::Justification::centredRight);
			const auto base = m.base(sel, param);
			for(int s = 0; s < steps; ++s)
			{
				if(!m.trig(sel, s))
					continue;
				const auto l = m.lock(sel, s, param);
				const auto v = l ? static_cast<int>(*l) : base;
				if(v < 0)
					continue;
				const auto r = m.trigRect(sel, s);
				const auto y = m.laneValueY(lane, v);
				const auto hot = lane == m_hoverLane && s == m_hoverStep;
				const auto thickness = hot ? 2.5f : l ? 1.75f : 1.25f;
				if(m.isSelected(s))
					_g.setColour(rgb(l ? 0xf1f3f5 : g_label));
				else
					_g.setColour(l ? accent : rgb(g_grey, 0.55f));
				_g.fillRect(r.x, y - thickness / 2, r.w, thickness);
				if(!hot)
					continue;
				const auto label = m.valueText(param, v);
				const auto above = y - lt >= 15.0f;
				const juce::Rectangle<float> area(r.x, above ? y - 15.0f : y + 2.0f, 40.0f, 13.0f);
				_g.setColour(rgb(g_timeline, 0.8f));
				_g.fillRoundedRectangle(area.withWidth(juce::Font(10.5f).getStringWidthFloat(utf8(label)) + 6.0f), 2.0f);
				text(_g, label, area.translated(3.0f, 0.0f), 10.5f, rgb(g_bright));
			}
		}

		// A band being swept.
		if(const auto& band = m.band(); band && band->track >= 0)
		{
			const juce::Rectangle<float> r(x0 + band->from * sw, m.rowTop(band->track) + 1.5f,
				(band->to - band->from) * sw, rh - 3.0f);
			_g.setColour(accent.withAlpha(0.1f));
			_g.fillRoundedRectangle(r, 3.0f);
			_g.setColour(accent.withAlpha(0.75f));
			_g.drawRoundedRectangle(r, 3.0f, 1.0f);
		}

		if(playStep >= 0 && playStep < steps)
		{
			_g.setColour(juce::Colours::white.withAlpha(0.5f));
			_g.fillRect(m.stepX(playStep), top, 1.0f, bottom - top);
		}
	}

	void SequencerView::paintModule(juce::Graphics& _g) const
	{
		const auto& m = m_model;
		const auto x0 = m.timelineWidth();
		_g.setColour(rgb(g_moduleBg));
		_g.fillRect(x0, Model::g_topBar, m.width() - x0, m.height() - Model::g_topBar);
		_g.setColour(rgb(g_edge));
		_g.fillRect(x0, Model::g_topBar, 1.0f, m.height() - Model::g_topBar);
		if(!m.hasView())
			return;

		const auto sel = m.selectedTrack();
		const auto accent = rgb(m.trackColour(sel));
		const auto name = utf8(m.trackName(sel));
		const juce::Font nameFont(17.0f);
		const auto nameWidth = nameFont.getStringWidthFloat(name);
		_g.setColour(accent);
		_g.setFont(nameFont);
		_g.drawText(name, juce::Rectangle<float>(x0 + 16, Model::g_topBar + 14, nameWidth + 4, 24),
			juce::Justification::centredLeft);
		text(_g, "Track " + std::to_string(sel + 1), {x0 + 26 + nameWidth, Model::g_topBar + 17, 80, 20}, 10.5f,
			rgb(g_caption));

		if(!m.selection().empty())
		{
			const auto chip = rect(m.chip());
			_g.setColour(accent.withAlpha(0.13f));
			_g.fillRoundedRectangle(chip, 10.0f);
			text(_g, m.selectionText(), chip, 10.5f, accent, juce::Justification::centred);
		}

		if(m.pages() > 1)
		{
			const auto first = m.pageTab(0);
			_g.setColour(rgb(g_well));
			_g.fillRoundedRectangle(first.x - 2, first.y - 2, first.w * static_cast<float>(m.pages()) + 4, first.h + 4, 4.0f);
			for(int p = 0; p < m.pages(); ++p)
			{
				const auto r = rect(m.pageTab(p));
				if(p == m.page())
				{
					_g.setColour(rgb(g_tabOn));
					_g.fillRoundedRectangle(r, 3.0f);
				}
				text(_g, m.pageName(p), r, 13.0f, rgb(p == m.page() ? g_bright : g_label), juce::Justification::centred);
			}
		}

		const auto groups = m.groups();
		for(size_t g = 0; g < groups.size(); ++g)
		{
			const auto y = m.groupTop(static_cast<int>(g));
			if(g > 0)
			{
				_g.setColour(rgb(g_rule));
				_g.fillRect(x0 + 16, y - Model::g_groupGap / 2 - 0.5f, Model::g_number * 4, 1.0f);
			}
			text(_g, groups[g].name, {x0 + 16, y, 200, Model::g_groupHeader}, 10.5f, rgb(g_dim));
			for(int p = groups[g].first; p < groups[g].first + 8; ++p)
			{
				const auto r = m.number(p);
				if(r.empty())
					continue;
				text(_g, m.numberLabel(p), {r.x, r.y, r.w - 6, 14}, 10.5f, rgb(g_caption));
				juce::Colour colour = rgb(g_faint);
				switch(m.valueState(p))
				{
				case Model::ValueState::Base:		colour = rgb(g_bright); break;
				case Model::ValueState::Unlocked:	colour = rgb(0x7c838d); break;
				case Model::ValueState::SomeLocked:	colour = accent.withAlpha(0.66f); break;
				case Model::ValueState::Locked:		colour = accent; break;
				case Model::ValueState::Unknown:	break;
				}
				text(_g, m.valueRangeText(p), {r.x, r.y + 14, r.w - 4, 22}, 17.0f, colour);
			}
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

	void SequencerView::setHover(const int _lane, const int _step)
	{
		if(_lane == m_hoverLane && _step == m_hoverStep)
			return;
		m_hoverLane = _lane;
		m_hoverStep = _step;
		repaint();
	}

	void SequencerView::onMouseMove(const Rml::Event& _event)
	{
		// A drag keeps the segment it took hold of.
		float x, y;
		if(m_gesture != Gesture::None || !pointerToBoard(_event, x, y))
			return;
		const auto hit = m_model.hitTest(x, y);
		if(hit.kind == Model::HitKind::Lane && m_model.trig(m_model.selectedTrack(), hit.step))
			setHover(hit.lane, hit.step);
		else
			setHover(-1, -1);
	}

	void SequencerView::onMouseDown(Rml::Event& _event)
	{
		onMouseUp();
		if(juceRmlUi::helper::getMouseButton(_event) != juceRmlUi::MouseButton::Left
			|| juceRmlUi::helper::isContextMenu(_event))
			return;
		float x, y;
		if(!pointerToBoard(_event, x, y))
			return;
		const auto add = juceRmlUi::helper::getKeyModCtrl(_event) || juceRmlUi::helper::getKeyModCommand(_event);
		const auto range = juceRmlUi::helper::getKeyModShift(_event);
		const auto hit = m_model.hitTest(x, y);
		m_downX = x;
		m_downY = y;
		m_moved = false;

		switch(hit.kind)
		{
		case Model::HitKind::PlayButton:
			m_transport = m_model.playStep() >= 0 ? md::PanelControl::Stop : md::PanelControl::Play;
			m_gesture = Gesture::Transport;
			if(m_press)
				m_press(m_transport, true);
			break;
		case Model::HitKind::PanelButton:
			if(m_close)
				m_close();
			return;
		case Model::HitKind::PageTab:
			m_model.setPage(hit.page);
			break;
		case Model::HitKind::Chip:
			m_model.clearSelection();
			break;
		case Model::HitKind::Number:
			// The module edits the selected trigs' locks; the kit's own values are edited on the panel for now.
			if(!m_model.selection().empty())
			{
				m_gesture = Gesture::Number;
				beginEdit(hit.param, y);
			}
			break;
		case Model::HitKind::Track:
			m_model.selectTrack(hit.track);
			break;
		case Model::HitKind::Cell:
		{
			const auto keep = (add || range) && hit.track == m_model.selectedTrack() ? m_model.selection()
				: std::vector<int>{};
			if(m_model.trig(hit.track, hit.step))
			{
				m_model.clickTrig(hit.track, hit.step, add, range, false);
				m_sweepAnchor = hit.step;
			}
			else
			{
				if(!add && !range)
					m_model.selectTrack(hit.track);
				m_sweepAnchor = -1;
			}
			m_gesture = Gesture::Sweep;
			m_sweepTrack = hit.track;
			m_sweepFrom = m_model.stepAt(x);
			m_sweepKeep = keep;
			break;
		}
		case Model::HitKind::Lane:
		{
			const auto track = m_model.selectedTrack();
			if(!m_model.trig(track, hit.step))
				return;
			m_model.clickTrig(track, hit.step, add, range, true);
			if(!add && !range)
			{
				m_gesture = Gesture::Lane;
				m_editLane = hit.lane;
				beginEdit(hit.param, y);
				m_editOrigin = m_model.laneValueAt(hit.lane, y);
				setHover(hit.lane, hit.step);
			}
			break;
		}
		case Model::HitKind::None:
			return;
		}
		// Not stopped here: RmlUi looks for a double click only on a mousedown that went on propagating.
		repaint();
	}

	void SequencerView::beginEdit(const int _param, const float _y)
	{
		m_editParam = _param;
		m_downY = _y;
		m_editSteps = m_model.selection();
		m_editStart.clear();
		for(const auto s : m_editSteps)
		{
			const auto v = m_model.value(m_model.selectedTrack(), s, _param);
			m_editStart.push_back(v < 0 ? 64 : v);
		}
		m_editSent = m_editStart;
	}

	void SequencerView::applyEdit(const int _delta)
	{
		const auto track = m_model.selectedTrack();
		for(size_t k = 0; k < m_editSteps.size(); ++k)
		{
			const auto v = std::clamp(m_editStart[k] + _delta, 0, static_cast<int>(Model::g_maxValue));
			// A trig's first lock is sent even at its own value, so the lane shows it as locked.
			if(v == m_editSent[k] && m_model.lock(track, m_editSteps[k], m_editParam))
				continue;
			if(const auto edit = m_model.lockEdit(track, m_editSteps[k], m_editParam, v))
			{
				submit(*edit);
				m_editSent[k] = v;
			}
		}
	}

	void SequencerView::onDrag(Rml::Event& _event)
	{
		float x, y;
		if(m_gesture == Gesture::None || !pointerToBoard(_event, x, y))
			return;
		_event.StopPropagation();

		switch(m_gesture)
		{
		case Gesture::Sweep:
			if(!m_moved && std::abs(x - m_downX) < 3.0f)
				return;
			m_moved = true;
			m_model.sweep(m_sweepTrack, m_sweepFrom, m_model.stepAt(x), m_sweepKeep, m_sweepAnchor);
			repaint();
			break;
		case Gesture::Lane:
			if(!m_moved && std::abs(y - m_downY) < 2.0f)
				return;
			m_moved = true;
			applyEdit(m_model.laneValueAt(m_editLane, y) - m_editOrigin);
			break;
		case Gesture::Number:
		{
			const auto fine = juceRmlUi::helper::getKeyModShift(_event);
			const auto delta = (m_downY - y) / (fine ? 8.0f : 2.0f);
			if(!m_moved && std::abs(delta) < 1.0f)
				return;
			m_moved = true;
			applyEdit(static_cast<int>(std::lround(delta)));
			break;
		}
		case Gesture::Transport:
		case Gesture::None:
			break;
		}
	}

	void SequencerView::onMouseUp()
	{
		if(m_gesture == Gesture::Lane)
			setHover(-1, -1);
		if(m_gesture == Gesture::Transport && m_press)
			m_press(m_transport, false);
		if(m_gesture == Gesture::Sweep && m_model.band())
		{
			m_model.endSweep();
			repaint();
		}
		m_gesture = Gesture::None;
	}

	void SequencerView::onDoubleClick(Rml::Event& _event)
	{
		float x, y;
		if(!pointerToBoard(_event, x, y))
			return;
		const auto hit = m_model.hitTest(x, y);
		const auto track = m_model.selectedTrack();
		switch(hit.kind)
		{
		case Model::HitKind::Cell:
			// Adds a trig, or takes one away.
			submit(m_model.trigEdit(hit.track, hit.step, !m_model.trig(hit.track, hit.step)));
			break;
		case Model::HitKind::Lane:
		{
			// Clears the lock, on all the selected trigs if this is one of them.
			if(!m_model.trig(track, hit.step))
				return;
			const auto steps = m_model.isSelected(hit.step) ? m_model.selection() : std::vector<int>{hit.step};
			for(const auto s : steps)
				if(const auto edit = m_model.unlockEdit(track, s, hit.param))
					submit(*edit);
			break;
		}
		case Model::HitKind::Number:
			for(const auto s : m_model.selection())
				if(const auto edit = m_model.unlockEdit(track, s, hit.param))
					submit(*edit);
			break;
		default:
			return;
		}
		_event.StopPropagation();
	}

	void SequencerView::submit(const md::RamEdit& _edit)
	{
		// A full queue drops the edit; the published pattern shows what landed.
		if(const auto bridge = m_bridge.lock())
			(void)bridge->submit(_edit);
	}
}
