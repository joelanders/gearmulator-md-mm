#include "mdSequencerModel.h"

#include "mdMachineTable.h"

#include <algorithm>
#include <cmath>

namespace mdJucePlugin
{
	namespace
	{
		constexpr const char* g_mdParams[] =
		{
			"Synth A", "Synth B", "Synth C", "Synth D", "Synth E", "Synth F", "Synth G", "Synth H",
			"Amp mod depth", "Amp mod rate", "EQ frequency", "EQ gain", "Filter base", "Filter width", "Filter Q",
			"Sample rate",
			"Distortion", "Volume", "Pan", "Delay send", "Reverb send", "LFO speed", "LFO depth", "LFO mix"
		};

		constexpr const char* g_mmParams[] =
		{
			"Synth A", "Synth B", "Synth C", "Synth D", "Synth E", "Synth F", "Synth G", "Synth H",
			"Amp attack", "Amp hold", "Amp decay", "Amp release", "Amp distortion", "Amp volume", "Amp pan", "Portamento",
			"Filter base", "Filter width", "Highpass Q", "Lowpass Q", "Filter attack", "Filter decay", "Base offset",
			"Width offset",
			"EQ frequency", "EQ gain", "Sample rate", "Delay time", "Delay send", "Delay feedback", "Delay base",
			"Delay width"
		};

		// The MM's names within their group, where the group's heading says the rest.
		constexpr const char* g_mmShort[] =
		{
			"Attack", "Hold", "Decay", "Release", "Distortion", "Volume", "Pan", "Portamento",
			"Base", "Width", "Highpass Q", "Lowpass Q", "Attack", "Decay", "Base offset", "Width offset"
		};

		constexpr const char* g_mmLfoParams[] =
		{
			"page", "target", "trigger", "waveform", "multiplier", "speed", "interlace", "depth"
		};

		constexpr uint8_t g_defaultNote = 0x30;
		constexpr uint8_t g_none = 0xff;

		std::string capitalised(std::string _s)
		{
			if(!_s.empty() && _s[0] >= 'a' && _s[0] <= 'z')
				_s[0] = static_cast<char>(_s[0] - 'a' + 'A');
			return _s;
		}
	}

	SequencerModel::SequencerModel(const md::MachineModel _model, const float _width, const float _height)
		: m_model(_model)
		, m_layout(md::RamBridge::layoutFor(_model))
		, m_tracks(md::RamBridge::layoutFor(_model).tracks)
		, m_width(_width)
		, m_height(_height)
	{
		for(auto& notes : m_view.notes)
			notes.fill(g_none);
	}

	void SequencerModel::setView(const md::RamPatternView& _view)
	{
		const bool other = _view.pattern != m_view.pattern;
		m_view = _view;
		if(other)
		{
			clearSelection();
			m_band.reset();
		}
		else
		{
			// Trigs removed since, here or on the machine, leave the selection.
			m_selection.erase(std::remove_if(m_selection.begin(), m_selection.end(),
				[this](const int _s) { return !trig(m_selected, _s); }), m_selection.end());
			if(m_anchor >= 0 && !trig(m_selected, m_anchor))
				m_anchor = -1;
		}
		updateLanes();
	}

	int SequencerModel::steps() const
	{
		if(m_view.length == 0)
			return 16;
		return std::clamp(static_cast<int>(m_view.length), 1, m_layout.steps);
	}

	bool SequencerModel::trig(const int _track, const int _step) const
	{
		if(_track < 0 || _track >= m_tracks || _step < 0 || _step >= 64)
			return false;
		return (m_view.trigs[static_cast<size_t>(_track)] >> _step & 1) != 0;
	}

	bool SequencerModel::locked(const int _track, const int _step) const
	{
		if(_step < 0 || _step >= 64)
			return false;
		for(int r = 0; r < m_view.rowCount; ++r)
		{
			const auto& row = m_view.rows[static_cast<size_t>(r)];
			if(row.track == _track && row.values[static_cast<size_t>(_step)] != g_none)
				return true;
		}
		return false;
	}

	std::optional<uint8_t> SequencerModel::lock(const int _track, const int _step, const int _param) const
	{
		if(_step < 0 || _step >= 64)
			return {};
		for(int r = 0; r < m_view.rowCount; ++r)
		{
			const auto& row = m_view.rows[static_cast<size_t>(r)];
			if(row.track == _track && row.param == _param && row.values[static_cast<size_t>(_step)] != g_none)
				return row.values[static_cast<size_t>(_step)];
		}
		return {};
	}

	int SequencerModel::base(const int _track, const int _param) const
	{
		if(!hasView() || _track < 0 || _track >= m_tracks || _param < 0 || _param >= 64)
			return -1;
		const auto v = m_view.kit.params[static_cast<size_t>(_track)][static_cast<size_t>(_param)];
		return v == g_none ? -1 : v;
	}

	int SequencerModel::value(const int _track, const int _step, const int _param) const
	{
		if(const auto l = lock(_track, _step, _param))
			return *l;
		return base(_track, _param);
	}

	const MachineInfo* SequencerModel::machine(const int _track) const
	{
		if(!hasView() || _track < 0 || _track >= m_tracks)
			return nullptr;
		return findMachine(m_model, m_view.kit.machines[static_cast<size_t>(_track)]);
	}

	std::string SequencerModel::trackName(const int _track) const
	{
		if(const auto* m = machine(_track))
			return m->name;
		return "Track " + std::to_string(_track + 1);
	}

	std::string SequencerModel::kitName() const
	{
		return hasView() ? std::string(m_view.kit.name.data()) : std::string{};
	}

	std::string SequencerModel::laneLabel(const int _param) const
	{
		if(_param >= 0 && _param < 8)
		{
			if(const auto* m = machine(m_selected))
				return m->knobs[static_cast<size_t>(_param)] ? m->knobs[static_cast<size_t>(_param)] : "";
		}
		return paramName(m_model, _param);
	}

	std::string SequencerModel::numberLabel(const int _param) const
	{
		if(_param < 8)
			return laneLabel(_param);
		if(m_model == md::MachineModel::Monomachine)
		{
			if(_param < 24)
				return g_mmShort[_param - 8];
			if(_param >= 32 && _param < 56)
				return capitalised(g_mmLfoParams[_param % 8]);
		}
		return paramName(m_model, _param);
	}

	bool SequencerModel::bipolar(const int _param) const
	{
		if(m_model == md::MachineModel::Monomachine)
			return _param == 14 || _param == 25;	// amp pan, EQ gain
		return _param == 11 || _param == 18;	// EQ gain, pan
	}

	std::string SequencerModel::valueText(const int _param, const int _value) const
	{
		if(_value < 0)
			return "\xe2\x80\x93";	// en dash
		const auto v = bipolar(_param) ? _value - 64 : _value;
		return v < 0 ? "\xe2\x88\x92" + std::to_string(-v) : std::to_string(v);	// minus sign
	}

	uint32_t SequencerModel::trackColour(const int _track) const
	{
		const auto* m = machine(_track);
		if(!m)
			return 0xc9ced6;
		const std::string name(m->name);
		const auto family = name.substr(0, name.find('-'));
		struct Family
		{
			const char* name;
			uint32_t colour;
		};
		constexpr Family families[] =
		{
			{"TRX", 0xe39a4c}, {"EFM", 0x4fb5a3}, {"E12", 0xd77a98}, {"PI", 0x9dc46b}, {"ROM", 0xb48ee0},
			{"RAM", 0x6f9be0}, {"SWAVE", 0x6f9be0}, {"SID", 0xb48ee0}, {"DPRO", 0xe0c25a}, {"FM+", 0x4fb5a3},
			{"VO", 0xd77a98}, {"FX", 0x9dc46b}
		};
		for(const auto& f : families)
			if(family == f.name)
				return f.colour;
		return 0xc9ced6;
	}

	void SequencerModel::selectTrack(const int _track)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		m_selected = _track;
		clearSelection();
		updateLanes();
	}

	bool SequencerModel::isSelected(const int _step) const
	{
		return std::find(m_selection.begin(), m_selection.end(), _step) != m_selection.end();
	}

	void SequencerModel::clearSelection()
	{
		m_selection.clear();
		m_anchor = -1;
	}

	void SequencerModel::clickTrig(const int _track, const int _step, const bool _add, const bool _range,
		const bool _inLane)
	{
		if(!trig(_track, _step))
			return;
		const bool picked = _track == m_selected && isSelected(_step);
		std::vector<int> selection;
		if(_track != m_selected)
			selection = {_step};
		else if(_add)
		{
			selection = m_selection;
			if(picked)
				selection.erase(std::find(selection.begin(), selection.end(), _step));
			else
				selection.push_back(_step);
		}
		else if(_range && m_anchor >= 0)
		{
			for(int s = std::min(m_anchor, _step); s <= std::max(m_anchor, _step); ++s)
				if(trig(_track, s))
					selection.push_back(s);
		}
		else if(_inLane && picked)
			selection = m_selection;
		else if(!(picked && m_selection.size() == 1 && !_inLane))
			selection = {_step};

		const auto anchor = _range && m_anchor >= 0 && _track == m_selected ? m_anchor : _step;
		if(_track != m_selected)
		{
			m_selected = _track;
			updateLanes();
		}
		m_selection = std::move(selection);
		m_anchor = anchor;
	}

	void SequencerModel::sweep(const int _track, const float _from, const float _to, const std::vector<int>& _keep,
		const int _anchor)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		const auto a = std::min(_from, _to);
		const auto b = std::max(_from, _to);
		std::vector<int> selection = _track == m_selected ? _keep : std::vector<int>{};
		int first = -1;
		for(int s = 0; s < steps(); ++s)
		{
			if(!trig(_track, s) || static_cast<float>(s) >= b || static_cast<float>(s + 1) <= a)
				continue;
			if(first < 0)
				first = s;
			if(std::find(selection.begin(), selection.end(), s) == selection.end())
				selection.push_back(s);
		}
		if(_track != m_selected)
		{
			m_selected = _track;
			updateLanes();
		}
		m_selection = std::move(selection);
		m_anchor = _anchor >= 0 ? _anchor : first;
		m_band = Band{_track, a, b};
	}

	int SequencerModel::pages() const
	{
		return m_model == md::MachineModel::Monomachine ? 2 : 1;
	}

	void SequencerModel::setPage(const int _page)
	{
		m_page = std::clamp(_page, 0, pages() - 1);
	}

	std::string SequencerModel::pageName(const int _page) const
	{
		if(pages() < 2)
			return {};
		return _page == 0 ? "Sound" : "LFOs";
	}

	std::vector<SequencerModel::Group> SequencerModel::groups() const
	{
		if(m_model == md::MachineModel::Machinedrum)
			return {{"Synth", 0}, {"Effects", 8}, {"Routing", 16}};
		if(m_page == 0)
			return {{"Synth", 0}, {"Amp", 8}, {"Filter", 16}, {"Effects", 24}};
		return {{"LFO 1", 32}, {"LFO 2", 40}, {"LFO 3", 48}};
	}

	SequencerModel::ValueState SequencerModel::valueState(const int _param) const
	{
		if(!hasView())
			return ValueState::Unknown;
		if(m_selection.empty())
			return base(m_selected, _param) < 0 ? ValueState::Unknown : ValueState::Base;
		size_t locks = 0;
		for(const auto s : m_selection)
			if(lock(m_selected, s, _param))
				++locks;
		if(locks == 0)
			return ValueState::Unlocked;
		return locks == m_selection.size() ? ValueState::Locked : ValueState::SomeLocked;
	}

	std::string SequencerModel::valueRangeText(const int _param) const
	{
		if(m_selection.empty())
			return valueText(_param, base(m_selected, _param));
		int lo = 1000, hi = -1;
		for(const auto s : m_selection)
		{
			const auto v = value(m_selected, s, _param);
			if(v < 0)
				continue;
			lo = std::min(lo, v);
			hi = std::max(hi, v);
		}
		if(hi < 0)
			return valueText(_param, -1);
		if(lo == hi)
			return valueText(_param, lo);
		return valueText(_param, lo) + "\xe2\x80\x93" + valueText(_param, hi);
	}

	std::string SequencerModel::selectionText() const
	{
		if(m_selection.empty())
			return {};
		const auto pattern = patternName(m_view.pattern);
		if(m_selection.size() == 1)
			return pattern + " step " + std::to_string(m_selection.front() + 1);
		return pattern + ", " + std::to_string(m_selection.size()) + " trigs";
	}

	float SequencerModel::stepWidth() const
	{
		return stepsWidth() / static_cast<float>(steps());
	}

	float SequencerModel::stepX(const int _step) const
	{
		return g_gutter + static_cast<float>(_step) * stepWidth();
	}

	float SequencerModel::stepAt(const float _x) const
	{
		return std::clamp((_x - g_gutter) / stepWidth(), 0.0f, static_cast<float>(steps()));
	}

	float SequencerModel::rowHeight() const
	{
		const auto room = m_height - g_topBar - g_ruler - g_bottom - g_lanesMax;
		return std::clamp(room / static_cast<float>(m_tracks), g_rowMin, g_rowMax);
	}

	float SequencerModel::laneHeight() const
	{
		if(m_lanes.empty())
			return 0.0f;
		return std::min(g_laneMax, g_lanesMax / static_cast<float>(m_lanes.size()));
	}

	float SequencerModel::rowTop(const int _track) const
	{
		const auto lanes = static_cast<float>(m_lanes.size()) * laneHeight();
		return rowsTop() + static_cast<float>(_track) * rowHeight() + (_track > m_selected ? lanes : 0.0f);
	}

	float SequencerModel::rowsBottom() const
	{
		return rowsTop() + static_cast<float>(m_tracks) * rowHeight() + static_cast<float>(m_lanes.size()) * laneHeight();
	}

	float SequencerModel::laneTop(const int _lane) const
	{
		return rowTop(m_selected) + rowHeight() + static_cast<float>(_lane) * laneHeight();
	}

	float SequencerModel::laneValueY(const int _lane, const int _value) const
	{
		const auto h = laneHeight();
		return laneTop(_lane) + h - 4.0f - static_cast<float>(_value) / g_maxValue * std::max(4.0f, h - 8.0f);
	}

	int SequencerModel::laneValueAt(const int _lane, const float _y) const
	{
		const auto h = laneHeight();
		const auto v = (laneTop(_lane) + h - 4.0f - _y) / std::max(4.0f, h - 8.0f) * g_maxValue;
		return std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(g_maxValue));
	}

	SequencerModel::Rect SequencerModel::cell(const int _track, const int _step) const
	{
		return {stepX(_step), rowTop(_track), stepWidth(), rowHeight()};
	}

	SequencerModel::Rect SequencerModel::trigRect(const int _track, const int _step) const
	{
		return {stepX(_step) + 1.0f, rowTop(_track) + 3.0f, std::max(1.0f, stepWidth() - 2.0f), rowHeight() - 6.0f};
	}

	SequencerModel::Rect SequencerModel::playButton() const
	{
		return {132.0f, 10.0f, 32.0f, 24.0f};
	}

	SequencerModel::Rect SequencerModel::panelButton() const
	{
		return {m_width - 16.0f - 64.0f, 10.0f, 64.0f, 24.0f};
	}

	SequencerModel::Rect SequencerModel::chip() const
	{
		return {m_width - 16.0f - 112.0f, g_topBar + 14.0f, 112.0f, 20.0f};
	}

	SequencerModel::Rect SequencerModel::pageTab(const int _page) const
	{
		if(_page < 0 || _page >= pages() || pages() < 2)
			return {};
		return {timelineWidth() + 18.0f + static_cast<float>(_page) * 72.0f, g_topBar + 50.0f, 72.0f, 20.0f};
	}

	float SequencerModel::groupTop(const int _group) const
	{
		const auto top = g_topBar + (pages() > 1 ? 84.0f : 52.0f);
		return top + static_cast<float>(_group) * (g_groupHeader + 2 * g_numberHeight + g_groupGap);
	}

	bool SequencerModel::shown(const int _param) const
	{
		const auto gs = groups();
		for(const auto& g : gs)
			if(_param >= g.first && _param < g.first + 8)
				return !numberLabel(_param).empty();
		return false;
	}

	SequencerModel::Rect SequencerModel::number(const int _param) const
	{
		if(!shown(_param))
			return {};
		const auto gs = groups();
		int group = 0;
		while(group + 1 < static_cast<int>(gs.size()) && _param >= gs[static_cast<size_t>(group) + 1].first)
			++group;
		const auto slot = _param - gs[static_cast<size_t>(group)].first;
		return {timelineWidth() + 16.0f + static_cast<float>(slot % 4) * g_number,
			groupTop(group) + g_groupHeader + static_cast<float>(slot / 4) * g_numberHeight, g_number, g_numberHeight};
	}

	SequencerModel::Hit SequencerModel::hitTest(const float _x, const float _y) const
	{
		Hit hit;
		if(_y < g_topBar)
		{
			if(playButton().contains(_x, _y))
				hit.kind = HitKind::PlayButton;
			else if(panelButton().contains(_x, _y))
				hit.kind = HitKind::PanelButton;
			return hit;
		}

		if(_x >= timelineWidth())
		{
			if(!m_selection.empty() && chip().contains(_x, _y))
			{
				hit.kind = HitKind::Chip;
				return hit;
			}
			for(int p = 0; p < pages(); ++p)
			{
				if(pageTab(p).contains(_x, _y))
				{
					hit.kind = HitKind::PageTab;
					hit.page = p;
					return hit;
				}
			}
			for(const auto& g : groups())
			{
				for(int p = g.first; p < g.first + 8; ++p)
				{
					if(number(p).contains(_x, _y))
					{
						hit.kind = HitKind::Number;
						hit.param = p;
						return hit;
					}
				}
			}
			return hit;
		}

		if(_y < rowsTop() || !hasView())
			return hit;
		const auto inSteps = _x >= g_gutter && _x < g_gutter + stepsWidth();
		const auto step = std::clamp(static_cast<int>((_x - g_gutter) / stepWidth()), 0, steps() - 1);
		for(int t = 0; t < m_tracks; ++t)
		{
			if(_y < rowTop(t) || _y >= rowTop(t) + rowHeight())
				continue;
			hit.track = t;
			if(_x < g_gutter)
				hit.kind = HitKind::Track;
			else if(inSteps)
			{
				hit.kind = HitKind::Cell;
				hit.step = step;
			}
			return hit;
		}
		const auto lanesTop = laneTop(0);
		const auto lanesHeight = static_cast<float>(m_lanes.size()) * laneHeight();
		if(inSteps && !m_lanes.empty() && _y >= lanesTop && _y < lanesTop + lanesHeight)
		{
			hit.kind = HitKind::Lane;
			hit.track = m_selected;
			hit.step = step;
			hit.lane = std::clamp(static_cast<int>((_y - lanesTop) / laneHeight()), 0,
				static_cast<int>(m_lanes.size()) - 1);
			hit.param = m_lanes[static_cast<size_t>(hit.lane)];
		}
		return hit;
	}

	md::RamEdit SequencerModel::trigEdit(const int _track, const int _step, const bool _on) const
	{
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::Trig;
		edit.pattern = static_cast<uint8_t>(std::max(0, m_view.pattern));
		edit.track = static_cast<uint8_t>(_track);
		edit.step = static_cast<uint8_t>(_step);
		edit.on = _on;
		edit.note = noteFor(_track, _step);
		return edit;
	}

	std::optional<md::RamEdit> SequencerModel::lockEdit(const int _track, const int _step, const int _param,
		const int _value) const
	{
		if(!hasView() || _param < 0 || _param >= m_layout.lockParams || _step < 0 || _step >= steps()
			|| !trig(_track, _step))
			return {};
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::Lock;
		edit.pattern = static_cast<uint8_t>(m_view.pattern);
		edit.track = static_cast<uint8_t>(_track);
		edit.step = static_cast<uint8_t>(_step);
		edit.param = static_cast<uint8_t>(_param);
		edit.value = static_cast<uint8_t>(std::clamp(_value, 0, static_cast<int>(g_maxValue)));
		return edit;
	}

	std::optional<md::RamEdit> SequencerModel::unlockEdit(const int _track, const int _step, const int _param) const
	{
		if(!hasView() || !lock(_track, _step, _param))
			return {};
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::Unlock;
		edit.pattern = static_cast<uint8_t>(m_view.pattern);
		edit.track = static_cast<uint8_t>(_track);
		edit.step = static_cast<uint8_t>(_step);
		edit.param = static_cast<uint8_t>(_param);
		return edit;
	}

	std::string SequencerModel::paramName(const md::MachineModel _model, const int _param)
	{
		if(_param < 0)
			return {};
		if(_model == md::MachineModel::Machinedrum)
			return _param < static_cast<int>(std::size(g_mdParams)) ? g_mdParams[_param] : std::string{};
		if(_param < static_cast<int>(std::size(g_mmParams)))
			return g_mmParams[_param];
		const auto lfo = (_param - static_cast<int>(std::size(g_mmParams))) / 8;
		if(lfo >= 3)
			return {};
		return "LFO " + std::to_string(lfo + 1) + " " + g_mmLfoParams[_param % 8];
	}

	std::string SequencerModel::patternName(const int _pattern)
	{
		if(_pattern < 0 || _pattern >= 128)
			return {};
		const auto number = _pattern % 16 + 1;
		return std::string(1, static_cast<char>('A' + _pattern / 16)) + (number < 10 ? "0" : "") + std::to_string(number);
	}

	void SequencerModel::updateLanes()
	{
		m_lanes.clear();
		for(int r = 0; r < m_view.rowCount; ++r)
		{
			const auto& row = m_view.rows[static_cast<size_t>(r)];
			if(row.track == m_selected && std::find(m_lanes.begin(), m_lanes.end(), row.param) == m_lanes.end())
				m_lanes.push_back(row.param);
		}
		std::sort(m_lanes.begin(), m_lanes.end());
	}

	uint8_t SequencerModel::noteFor(const int _track, const int _step) const
	{
		if(m_model != md::MachineModel::Monomachine || _track < 0 || _track >= static_cast<int>(m_view.notes.size()))
			return g_defaultNote;
		// The note of the track's trig before this step, wrapping round the pattern, so a new trig fits the line.
		const auto& notes = m_view.notes[static_cast<size_t>(_track)];
		const auto n = steps();
		for(int i = 1; i < n; ++i)
		{
			const auto s = (_step - i + n) % n;
			if(trig(_track, s) && notes[static_cast<size_t>(s)] != g_none)
				return notes[static_cast<size_t>(s)];
		}
		return g_defaultNote;
	}
}
