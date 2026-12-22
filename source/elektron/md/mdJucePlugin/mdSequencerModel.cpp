#include "mdSequencerModel.h"

#include "mdMachineTable.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <sstream>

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

		constexpr const char* g_mmLfoParams[] =
		{
			"page", "target", "trigger", "waveform", "multiplier", "speed", "interlace", "depth"
		};

		constexpr uint8_t g_defaultNote = 0x30;
		constexpr uint8_t g_none = 0xff;

		using Mark = SequencerModel::Mark;

		constexpr uint8_t bitOf(const Mark _mark) { return static_cast<uint8_t>(1u << static_cast<int>(_mark)); }

		// The MM trig's parts, as StepState's mark bits.
		constexpr Mark g_partMarks[] = {Mark::Amp, Mark::Filter, Mark::Lfo};
		constexpr uint8_t g_parts = bitOf(Mark::Amp) | bitOf(Mark::Filter) | bitOf(Mark::Lfo);

		constexpr bool isPart(const Mark _mark) { return (bitOf(_mark) & g_parts) != 0; }

		// The MM's trig block for a mark; it has no accent.
		std::optional<md::RamMmTrig> mmBlock(const Mark _mark)
		{
			switch(_mark)
			{
			case Mark::Amp:		return md::RamMmTrig::Amp;
			case Mark::Filter:	return md::RamMmTrig::Filter;
			case Mark::Lfo:		return md::RamMmTrig::Lfo;
			case Mark::Slide:	return md::RamMmTrig::Slide;
			case Mark::Swing:	return md::RamMmTrig::Swing;
			default:			return std::nullopt;
			}
		}

		std::optional<Mark> mmMark(const uint8_t _block)
		{
			for(int f = 0; f < static_cast<int>(Mark::Count); ++f)
				if(const auto b = mmBlock(static_cast<Mark>(f)); b && static_cast<uint8_t>(*b) == _block)
					return static_cast<Mark>(f);
			return std::nullopt;
		}

		template<typename T> bool contains(const std::vector<T>& _v, const T& _x)
		{
			return std::find(_v.begin(), _v.end(), _x) != _v.end();
		}

		template<typename T> void tidy(std::vector<T>& _v)
		{
			std::sort(_v.begin(), _v.end());
			_v.erase(std::unique(_v.begin(), _v.end()), _v.end());
		}

		std::vector<uint8_t> parseList(const std::string& _s)
		{
			std::vector<uint8_t> out;
			if(_s == "-")
				return out;
			std::stringstream ss(_s);
			std::string item;
			while(std::getline(ss, item, ','))
			{
				if(item.empty() || item.find_first_not_of("0123456789") != std::string::npos || item.size() > 3)
					continue;
				const auto v = std::stoi(item);
				if(v < 64)
					out.push_back(static_cast<uint8_t>(v));
			}
			tidy(out);
			return out;
		}

		std::string printList(const std::vector<uint8_t>& _v)
		{
			if(_v.empty())
				return "-";
			std::string out;
			for(const auto p : _v)
				out += (out.empty() ? "" : ",") + std::to_string(p);
			return out;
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
		relayout();
	}

	void SequencerModel::setView(const md::RamPatternView& _view)
	{
		const bool other = _view.pattern != m_view.pattern;
		m_view = _view;
		watchMachines();
		if(other)
		{
			m_pendingPick.clear();
			m_cursor.reset();
			m_picked.clear();
			m_anchor.reset();
			m_band.reset();
		}
		else
		{
			// Trigs removed since, here or on the machine, leave the selection.
			m_picked.erase(std::remove_if(m_picked.begin(), m_picked.end(),
				[this](const Trig& _t) { return !trig(_t.track, _t.step) || _t.step >= steps(); }), m_picked.end());
			if(m_anchor && (!trig(m_anchor->track, m_anchor->step) || m_anchor->step >= steps()))
				m_anchor.reset();
			// What a paste or move put down joins the selection once the machine has it.
			for(auto it = m_pendingPick.begin(); it != m_pendingPick.end();)
			{
				if(!trig(it->track, it->step))
				{
					++it;
					continue;
				}
				if(!isPicked(it->track, it->step))
					m_picked.push_back(*it);
				it = m_pendingPick.erase(it);
			}
			tidy(m_picked);
		}
		if(!m_mutesPending)
			adoptMutes();
		// A machine changed in the kit has other knobs, and notes move the notes lane's range.
		relayout();
	}

	// Notes

	int SequencerModel::note(const int _track, const int _step) const
	{
		if(!hasNotes() || _track < 0 || _track >= static_cast<int>(m_view.notes.size()) || !trig(_track, _step))
			return -1;
		const auto n = m_view.notes[static_cast<size_t>(_track)][static_cast<size_t>(_step)];
		return n == g_none ? -1 : n;
	}

	void SequencerModel::expectNote(const int _track, const int _step, const int _note)
	{
		if(note(_track, _step) >= 0)
			m_view.notes[static_cast<size_t>(_track)][static_cast<size_t>(_step)] = static_cast<uint8_t>(_note);
	}

	std::string SequencerModel::noteName(const int _note)
	{
		static constexpr const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
		if(_note < 0 || _note > 127)
			return {};
		return names[_note % 12] + std::to_string(_note / 12 - 2);
	}

	// Mutes and solos

	bool SequencerModel::muted(const int _track) const
	{
		return _track >= 0 && _track < m_tracks && (m_userMutes >> _track & 1) != 0;
	}

	bool SequencerModel::soloed(const int _track) const
	{
		return _track >= 0 && _track < m_tracks && (m_solos >> _track & 1) != 0;
	}

	bool SequencerModel::silent(const int _track) const
	{
		return _track >= 0 && _track < m_tracks && (m_view.mutes >> _track & 1) != 0;
	}

	uint16_t SequencerModel::wantedMutes() const
	{
		return static_cast<uint16_t>((m_userMutes | (m_solos ? static_cast<uint16_t>(~m_solos) : 0)) & trackMask());
	}

	void SequencerModel::clickMute(const int _track)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		m_userMutes = static_cast<uint16_t>(m_userMutes ^ 1u << _track);
		m_mutesPending = true;
		tracksChanged();
	}

	void SequencerModel::clickSolo(const int _track, const bool _add)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		const auto bit = static_cast<uint16_t>(1u << _track);
		if(_add)
			m_solos = static_cast<uint16_t>(m_solos ^ bit);
		else
			m_solos = m_solos == bit ? uint16_t{0} : bit;
		m_mutesPending = true;
		tracksChanged();
	}

	void SequencerModel::settleMutes()
	{
		m_mutesPending = false;
		adoptMutes();
	}

	void SequencerModel::adoptMutes()
	{
		if(!hasView() || m_view.mutes == wantedMutes())
			return;
		m_solos = 0;
		m_userMutes = static_cast<uint16_t>(m_view.mutes & trackMask());
		++m_tracksRevision;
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
		if(hasNotes())
		{
			const auto any = mmBits(_track, md::RamMmTrig::Amp) | mmBits(_track, md::RamMmTrig::Filter)
				| mmBits(_track, md::RamMmTrig::Lfo) | mmBits(_track, md::RamMmTrig::Note);
			return (any >> _step & 1) != 0;
		}
		return (m_view.trigs[static_cast<size_t>(_track)] >> _step & 1) != 0;
	}

	uint64_t SequencerModel::mmBits(const int _track, const md::RamMmTrig _block) const
	{
		const auto t = static_cast<size_t>(_track);
		if(_track < 0 || t >= m_view.mmTrigs[0].size() || _block >= md::RamMmTrig::Count)
			return 0;
		// The bridge reads the amp trigs as the pattern's trigs.
		return _block == md::RamMmTrig::Amp ? m_view.trigs[t] : m_view.mmTrigs[static_cast<size_t>(_block)][t];
	}

	bool SequencerModel::partial(const int _track, const int _step) const
	{
		return hasNotes() && trig(_track, _step)
			&& !(mark(_track, _step, Mark::Amp) && mark(_track, _step, Mark::Filter) && mark(_track, _step, Mark::Lfo));
	}

	bool SequencerModel::hasLocks(const int _track, const int _param) const
	{
		for(int r = 0; r < m_view.rowCount; ++r)
		{
			const auto& row = m_view.rows[static_cast<size_t>(r)];
			if(row.track == _track && row.param == _param)
				for(int s = 0; s < steps(); ++s)
					if(row.values[static_cast<size_t>(s)] != g_none)
						return true;
		}
		return false;
	}

	std::vector<uint8_t> SequencerModel::lockedParams(const int _track) const
	{
		std::vector<uint8_t> out;
		for(int r = 0; r < m_view.rowCount; ++r)
		{
			const auto& row = m_view.rows[static_cast<size_t>(r)];
			if(row.track == _track && hasLocks(_track, row.param))
				out.push_back(row.param);
		}
		tidy(out);
		return out;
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

	std::string SequencerModel::label(const int _track, const int _param) const
	{
		if(_param < 0 || _param >= m_layout.lockParams)
			return {};
		if(_param < g_groupSize)
		{
			if(const auto* m = machine(_track))
				return m->knobs[static_cast<size_t>(_param)] ? m->knobs[static_cast<size_t>(_param)] : "";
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

	std::string SequencerModel::rangeText(const int _param, const int _lo, const int _hi) const
	{
		if(_lo == _hi)
			return valueText(_param, _lo);
		return valueText(_param, _lo) + "\xe2\x80\x93" + valueText(_param, _hi);
	}

	// Sixteen colours round the hue circle, all as light and as strong as each other (OKLCH 0.72, 0.108), stepping over
	// mute's amber and solo's blue. The MD's tracks take them in order, down the board; the MM's six are spread over them.
	namespace
	{
		constexpr uint32_t g_palette[SequencerModel::g_colours] = {0xdf8793, 0xdf8c72, 0xd49659, 0xabaa55, 0x91b266,
			0x77b77b, 0x5cba92, 0x45bba8, 0x39b9bd, 0x41b5cf, 0x51b1da, 0x8aa1e9, 0xa19ae5, 0xb593da, 0xc78dca, 0xd688b3};
		constexpr int g_mmColours[] = {0, 2, 4, 7, 11, 14};
	}

	uint32_t SequencerModel::paletteColour(const int _index)
	{
		return g_palette[std::clamp(_index, 0, g_colours - 1)];
	}

	uint32_t SequencerModel::autoColour(const int _track) const
	{
		if(hasNotes())
			return paletteColour(g_mmColours[std::clamp(_track, 0, static_cast<int>(std::size(g_mmColours)) - 1)]);
		return paletteColour(_track);
	}

	uint32_t SequencerModel::ownColour(const int _track) const
	{
		return _track >= 0 && _track < m_tracks ? m_colours[static_cast<size_t>(_track)] : 0;
	}

	uint32_t SequencerModel::trackColour(const int _track) const
	{
		const auto own = ownColour(_track);
		return own ? own : autoColour(_track);
	}

	void SequencerModel::setTrackColour(const int _track, const uint32_t _rgb)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		m_colours[static_cast<size_t>(_track)] = _rgb & 0xffffff;
		tracksChanged();
	}

	void SequencerModel::openColours(const int _track)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		closePopups();
		m_coloursTrack = _track;
	}

	SequencerModel::Rect SequencerModel::coloursRect() const
	{
		// Under the track's name, or over it where the board ends too soon.
		if(m_coloursTrack < 0)
			return {};
		const auto w = 2 * g_menuPad + g_swatchColumns * (g_swatch + g_swatchGap) - g_swatchGap;
		const auto h = 2 * g_menuPad + 3 * g_swatch + 2 * g_swatchGap + 4.0f;
		const auto name = machineButton(m_coloursTrack);
		auto y = rowTop(m_coloursTrack) + m_rowHeight;
		if(y + h > m_height - 8.0f)
			y = std::max(g_topBar + 2.0f, rowTop(m_coloursTrack) - h);
		return {name.x, y, w, h};
	}

	SequencerModel::Rect SequencerModel::colourCell(const int _index) const
	{
		const auto r = coloursRect();
		if(r.empty() || _index < -1 || _index >= g_colours)
			return {};
		if(_index < 0)
			return {r.x + g_menuPad, r.y + g_menuPad, g_swatch, g_swatch};
		const auto c = static_cast<float>(_index % g_swatchColumns);
		const auto k = static_cast<float>(_index / g_swatchColumns);
		return {r.x + g_menuPad + c * (g_swatch + g_swatchGap),
			r.y + g_menuPad + g_swatch + 4.0f + g_swatchGap + k * (g_swatch + g_swatchGap), g_swatch, g_swatch};
	}

	SequencerModel::Hit SequencerModel::coloursHit(const float _x, const float _y) const
	{
		Hit hit;
		if(!coloursRect().contains(_x, _y))
		{
			hit.kind = HitKind::MenuOutside;
			return hit;
		}
		hit.kind = HitKind::MenuInside;
		hit.track = m_coloursTrack;
		// Auto's swatch and its name.
		const auto a = colourCell(-1);
		if(Rect{a.x, a.y, coloursRect().right() - g_menuPad - a.x, a.h}.contains(_x, _y))
		{
			hit.kind = HitKind::ColourCell;
			return hit;
		}
		for(int i = 0; i < g_colours; ++i)
		{
			if(!colourCell(i).contains(_x, _y))
				continue;
			hit.kind = HitKind::ColourCell;
			hit.param = i;
			break;
		}
		return hit;
	}

	std::vector<SequencerModel::Group> SequencerModel::groups() const
	{
		if(m_model == md::MachineModel::Machinedrum)
			return {{"Synth", 0}, {"Effects", 8}, {"Routing", 16}};
		return {{"Synth", 0}, {"Amp", 8}, {"Filter", 16}, {"Effects", 24}, {"LFO 1", 32}, {"LFO 2", 40}, {"LFO 3", 48}};
	}

	std::vector<int> SequencerModel::slots(const int _track, const int _group) const
	{
		const auto gs = groups();
		std::vector<int> out;
		if(_group < 0 || _group >= static_cast<int>(gs.size()))
			return out;
		for(int i = 0; i < g_groupSize; ++i)
		{
			const auto p = gs[static_cast<size_t>(_group)].first + i;
			if(!label(_track, p).empty())
				out.push_back(p);
		}
		return out;
	}

	// Selection

	bool SequencerModel::isPicked(const int _track, const int _step) const
	{
		return std::binary_search(m_picked.begin(), m_picked.end(), Trig{_track, _step});
	}

	std::vector<int> SequencerModel::pickedSteps(const int _track) const
	{
		std::vector<int> out;
		for(const auto& t : m_picked)
			if(t.track == _track)
				out.push_back(t.step);
		return out;
	}

	bool SequencerModel::isSliderPicked(const int _track, const int _param) const
	{
		return std::binary_search(m_pickedSliders.begin(), m_pickedSliders.end(), SliderPick{_track, _param});
	}

	bool SequencerModel::showsSlider(const int _track, const int _param) const
	{
		if(_track < 0 || _track >= m_tracks || _param < 0 || _param > 255)
			return false;
		const auto t = static_cast<size_t>(_track);
		if(contains(m_lanes[t], static_cast<uint8_t>(_param)))
			return true;
		for(const auto& page : m_pages[t])
			for(const auto& k : page.sliders)
				if(k.param == _param)
					return true;
		return false;
	}

	void SequencerModel::clickSlider(const int _track, const int _param, const bool _add)
	{
		if(!showsSlider(_track, _param))
			return;
		const SliderPick k{_track, _param};
		if(!_add)
			m_pickedSliders = {k};
		else if(isSliderPicked(_track, _param))
			m_pickedSliders.erase(std::find(m_pickedSliders.begin(), m_pickedSliders.end(), k));
		else
		{
			m_pickedSliders.push_back(k);
			tidy(m_pickedSliders);
		}
	}

	void SequencerModel::clearSliders()
	{
		m_pickedSliders.clear();
	}

	std::vector<SequencerModel::SliderPick> SequencerModel::sliderTargets(const int _track, const int _param) const
	{
		if(!isSliderPicked(_track, _param))
			return {{_track, _param}};
		std::vector<SliderPick> out;
		for(const auto& k : m_pickedSliders)
			if(showsSlider(k.track, k.param))
				out.push_back(k);
		return out;
	}

	std::vector<SequencerModel::Trig> SequencerModel::lanePairs(const int _track, const int _step, const int _param) const
	{
		if(!isPicked(_track, _step))
			return {{_track, _step}};
		const auto name = label(_track, _param);
		std::vector<Trig> out;
		for(const auto& t : m_picked)
			if(label(t.track, _param) == name)
				out.push_back(t);
		return out;
	}

	void SequencerModel::clearSelection()
	{
		m_pendingPick.clear();
		m_picked.clear();
		m_anchor.reset();
	}

	void SequencerModel::clickCell(const int _track, const int _step, const bool _add, const bool _range)
	{
		m_pendingPick.clear();
		if(!_add && !_range && _track >= 0 && _track < m_tracks && _step >= 0 && _step < steps())
			m_cursor = Trig{_track, _step};
		if(!trig(_track, _step))
		{
			if(!_add)
				clearSelection();
			return;
		}
		const Trig t{_track, _step};
		if(_add)
		{
			if(isPicked(_track, _step))
				m_picked.erase(std::find(m_picked.begin(), m_picked.end(), t));
			else
			{
				m_picked.push_back(t);
				tidy(m_picked);
			}
			m_anchor = t;
		}
		else if(_range && m_anchor)
		{
			m_picked.clear();
			const auto ta = std::min(m_anchor->track, _track), tb = std::max(m_anchor->track, _track);
			const auto sa = std::min(m_anchor->step, _step), sb = std::max(m_anchor->step, _step);
			for(int tr = ta; tr <= tb; ++tr)
				for(int s = sa; s <= sb; ++s)
					if(trig(tr, s))
						m_picked.push_back({tr, s});
		}
		else
		{
			m_picked = {t};
			m_anchor = t;
		}
	}

	void SequencerModel::trigMade(const int _track, const int _step)
	{
		if(_track < 0 || _track >= m_tracks || _step < 0 || _step >= steps())
			return;
		clearSelection();
		m_cursor = Trig{_track, _step};
	}

	void SequencerModel::pickMade(const int _track, const int _step, const bool _add)
	{
		if(_track < 0 || _track >= m_tracks || _step < 0 || _step >= steps())
			return;
		if(!_add)
			clearSelection();
		m_cursor = Trig{_track, _step};
		m_anchor = Trig{_track, _step};
		if(trig(_track, _step))
		{
			if(!isPicked(_track, _step))
				m_picked.push_back({_track, _step});
			tidy(m_picked);
		}
		else
			m_pendingPick.push_back({_track, _step});
	}

	void SequencerModel::endSweep()
	{
		m_band.reset();
		if(!m_picked.empty())
			m_cursor = m_picked.front();
	}

	void SequencerModel::sweep(const Band& _band, const std::vector<Trig>& _base)
	{
		m_pendingPick.clear();
		const auto ya = std::min(_band.y0, _band.y1), yb = std::max(_band.y0, _band.y1);
		const auto sw = stepWidth();
		const auto sa = std::max(0, static_cast<int>(std::floor((std::min(_band.x0, _band.x1) - g_gutter) / sw)));
		const auto sb = std::min(steps() - 1, static_cast<int>(std::floor((std::max(_band.x0, _band.x1) - g_gutter) / sw)));
		auto picked = _base;
		for(int t = 0; t < m_tracks; ++t)
		{
			const auto top = rowTop(t);
			if(top + m_rowHeight <= ya || top >= yb)
				continue;
			for(int s = sa; s <= sb; ++s)
				if(trig(t, s))
					picked.push_back({t, s});
		}
		// In a notes lane, the notes it touches.
		for(int t = 0; t < m_tracks; ++t)
		{
			for(int s = sa; s <= sb && notesHeight(t) > 0; ++s)
			{
				const auto r = noteRect(t, s);
				if(!r.empty() && r.y < yb && r.bottom() > ya)
					picked.push_back({t, s});
			}
		}
		tidy(picked);
		m_picked = std::move(picked);
		m_band = _band;
	}

	// What tracks show

	const SequencerModel::TrackView& SequencerModel::trackView(const int _track) const
	{
		static const TrackView none;
		if(_track < 0 || _track >= m_tracks)
			return none;
		return m_trackViews[static_cast<size_t>(_track)];
	}

	void SequencerModel::setTrackView(const int _track, TrackView _view)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		tidy(_view.lanes);
		m_trackViews[static_cast<size_t>(_track)] = std::move(_view);
		tracksChanged();
	}

	SequencerModel::TrackView SequencerModel::defaults(const int _track) const
	{
		TrackView v;
		v.open = v.opened = true;
		v.lanes = shown(_track, lockedParams(_track));
		return v;
	}

	bool SequencerModel::allOpen() const
	{
		return std::all_of(m_trackViews.begin(), m_trackViews.begin() + m_tracks, [](const TrackView& _v)
		{
			return _v.open;
		});
	}

	void SequencerModel::toggleTrack(const int _track, const bool _all)
	{
		if(_track < -1 || _track >= m_tracks)
			return;
		const auto open = _track < 0 ? !allOpen() : !trackView(_track).open;
		std::vector<int> tracks;
		if(_all || _track < 0)
			for(int t = 0; t < m_tracks; ++t)
				tracks.push_back(t);
		else
			tracks = {_track};
		for(const auto t : tracks)
		{
			auto& v = m_trackViews[static_cast<size_t>(t)];
			if(open && !v.opened)
				v = defaults(t);
			v.open = open;
		}
		tracksChanged();
	}

	std::string SequencerModel::saveTracks() const
	{
		// A line per track that has been opened: "track open lanes marks", lanes as "0,17" or "-", marks as the group past
		// the last or "-" (where versions with pages per track kept them).
		std::string out;
		const auto marks = std::to_string(groups().size());
		for(int t = 0; t < m_tracks; ++t)
		{
			const auto& v = m_trackViews[static_cast<size_t>(t)];
			if(!v.opened)
				continue;
			out += std::to_string(t) + ' ' + (v.open ? '1' : '0') + ' ' + printList(v.lanes) + ' ' + (v.marks ? marks : "-")
				+ '\n';
		}
		// The pages shown, unless as at first: "p pages".
		if(m_shownPages != std::vector<uint8_t>{0})
			out += "p " + printList(m_shownPages) + '\n';
		// While tracks are soloed, the mutes set here are only here: "s solos mutes", as track masks.
		if(m_solos)
			out += "s " + std::to_string(m_solos) + ' ' + std::to_string(m_userMutes) + '\n';
		// The colours chosen: "c track rrggbb".
		for(int t = 0; t < m_tracks; ++t)
		{
			if(const auto c = m_colours[static_cast<size_t>(t)])
			{
				char hex[8];
				std::snprintf(hex, sizeof(hex), "%06x", static_cast<unsigned>(c));
				out += "c " + std::to_string(t) + ' ' + hex + '\n';
			}
		}
		return out;
	}

	void SequencerModel::loadTracks(const std::string& _text)
	{
		m_trackViews = {};
		m_shownPages = {0};
		m_colours = {};
		m_solos = 0;
		const auto groupCount = groups().size();
		std::stringstream lines(_text);
		std::string line;
		while(std::getline(lines, line))
		{
			std::stringstream ss(line);
			if(line.rfind("c ", 0) == 0)
			{
				char c = 0;
				int t = -1;
				std::string hex;
				if(ss >> c >> t >> hex && t >= 0 && t < m_tracks && hex.size() == 6
					&& hex.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos)
					m_colours[static_cast<size_t>(t)] = static_cast<uint32_t>(std::stoul(hex, nullptr, 16));
				continue;
			}
			if(line.rfind("s ", 0) == 0)
			{
				unsigned solos = 0, mutes = 0;
				char s = 0;
				if(ss >> s >> solos >> mutes)
				{
					m_solos = static_cast<uint16_t>(solos & trackMask());
					m_userMutes = static_cast<uint16_t>(mutes & trackMask());
				}
				continue;
			}
			if(line.rfind("p ", 0) == 0)
			{
				auto pages = parseList(line.substr(2));
				pages.erase(std::remove_if(pages.begin(), pages.end(), [&](const uint8_t _g) { return _g >= groupCount; }),
					pages.end());
				tidy(pages);
				if(!pages.empty())
					m_shownPages = std::move(pages);
				continue;
			}
			int t = -1, open = 0;
			std::string lanes, marks = "-";
			if(!(ss >> t >> open >> lanes) || t < 0 || t >= m_tracks)
				continue;
			ss >> marks;
			auto& v = m_trackViews[static_cast<size_t>(t)];
			v.open = open != 0;
			v.opened = true;
			v.lanes = parseList(lanes);
			v.marks = contains(parseList(marks), static_cast<uint8_t>(groupCount));
		}
		m_menu.reset();
		m_mutesPending = hasView();
		tracksChanged();
	}

	void SequencerModel::tracksChanged()
	{
		++m_tracksRevision;
		relayout();
	}

	// The menu

	void SequencerModel::closePopups()
	{
		m_menu.reset();
		m_patternsOpen = false;
		m_speedsOpen = false;
		m_machinesTrack = -1;
		m_coloursTrack = -1;
	}

	void SequencerModel::openMenu(const int _track, const float _bottom, const bool _right)
	{
		if(_track < -1 || _track >= m_tracks)
			return;
		closePopups();
		m_menu = Menu{_track, _bottom, _right};
	}

	std::vector<int> SequencerModel::menuTracks() const
	{
		if(!m_menu)
			return {};
		if(m_menu->track >= 0)
			return {m_menu->track};
		std::vector<int> all;
		for(int t = 0; t < m_tracks; ++t)
			all.push_back(t);
		return all;
	}

	std::string SequencerModel::menuTitle() const
	{
		const auto ts = menuTracks();
		if(ts.empty())
			return {};
		if(menuTrack() < 0)
			return "All tracks";
		return trackName(ts.front()) + ", track " + std::to_string(ts.front() + 1);
	}

	std::vector<SequencerModel::MenuColumn> SequencerModel::menuLayout(Rect& _rect, Rect* _marks) const
	{
		_rect = {};
		if(_marks)
			*_marks = {};
		std::vector<MenuColumn> out;
		if(!m_menu)
			return out;
		const auto t = m_menu->track;
		const auto gs = groups();
		const auto count = static_cast<int>(gs.size());
		const auto perRow = std::min(count, g_menuColumnsPerRow);
		const auto rows = (count + perRow - 1) / perRow;

		// The tallest column of each row of columns sets its height.
		std::vector<float> rowHeights(static_cast<size_t>(rows), g_menuRow);
		for(int g = 0; g < count; ++g)
		{
			auto& h = rowHeights[static_cast<size_t>(g / perRow)];
			h = std::max(h, g_menuRow * static_cast<float>(1 + slots(t, g).size()));
		}
		// The marks' row first, over the columns.
		float height = 2 * g_menuPad + g_menuTitle + g_menuRow + g_menuGap + g_menuGap * static_cast<float>(rows - 1);
		for(const auto h : rowHeights)
			height += h;
		const auto width = 2 * g_menuPad + g_menuColumn * static_cast<float>(perRow) + g_menuGap * static_cast<float>(perRow - 1);
		const auto left = m_menu->right ? std::max(8.0f, choiceX() - width) : g_gutter + 4.0f;
		const auto top = std::max(50.0f, std::min(m_height - height - 10.0f, m_menu->bottom + 2.0f));
		_rect = {left, top, width, height};

		auto y = top + g_menuPad + g_menuTitle;
		if(_marks)
			*_marks = {left + g_menuPad, y, g_menuColumn, g_menuRow};
		y += g_menuRow + g_menuGap;
		for(int row = 0; row < rows; ++row)
		{
			for(int c = 0; c < perRow; ++c)
			{
				const auto g = row * perRow + c;
				if(g >= count)
					break;
				MenuColumn column;
				column.group = g;
				const auto x = left + g_menuPad + static_cast<float>(c) * (g_menuColumn + g_menuGap);
				column.heading.row = {x, y, g_menuColumn, g_menuRow};
				auto iy = y + g_menuRow;
				for(const auto p : slots(t, g))
				{
					MenuItem item;
					item.param = p;
					item.row = {x, iy, g_menuColumn, g_menuRow};
					column.items.push_back(item);
					iy += g_menuRow;
				}
				out.push_back(std::move(column));
			}
			y += rowHeights[static_cast<size_t>(row)] + g_menuGap;
		}
		return out;
	}

	SequencerModel::Rect SequencerModel::menuRect() const
	{
		Rect r;
		(void)menuLayout(r);
		return r;
	}

	std::vector<SequencerModel::MenuColumn> SequencerModel::menuColumns() const
	{
		Rect r;
		return menuLayout(r);
	}

	SequencerModel::Rect SequencerModel::menuMarks() const
	{
		Rect r, marks;
		(void)menuLayout(r, &marks);
		return marks;
	}

	bool SequencerModel::menuShows(const int _param) const
	{
		// What shows: a closed track shows nothing.
		auto any = false;
		for(const auto t : menuTracks())
		{
			if(label(t, _param).empty())
				continue;
			const auto& v = trackView(t);
			if(!v.open || !contains(v.lanes, static_cast<uint8_t>(_param)))
				return false;
			any = true;
		}
		return any;
	}

	bool SequencerModel::menuShowsMarks() const
	{
		const auto ts = menuTracks();
		return !ts.empty() && std::all_of(ts.begin(), ts.end(), [this](const int _t) { return showsMarks(_t); });
	}

	bool SequencerModel::menuLit(const int _track) const
	{
		return m_menu && contains(menuTracks(), _track);
	}

	SequencerModel::TrackView& SequencerModel::openForChoice(const int _track)
	{
		auto& v = m_trackViews[static_cast<size_t>(_track)];
		if(!v.open)
			v = {};
		v.open = v.opened = true;
		return v;
	}

	void SequencerModel::chooseParam(const int _param)
	{
		// On each of the menu's tracks whose machine has the parameter.
		const auto add = !menuShows(_param);
		const auto p = static_cast<uint8_t>(_param);
		for(const auto t : menuTracks())
		{
			if(label(t, _param).empty())
				continue;
			auto& lanes = openForChoice(t).lanes;
			if(add)
				lanes.push_back(p);
			else
				lanes.erase(std::remove(lanes.begin(), lanes.end(), p), lanes.end());
			tidy(lanes);
		}
		tracksChanged();
	}

	void SequencerModel::chooseMarks()
	{
		const auto show = !menuShowsMarks();
		for(const auto t : menuTracks())
			openForChoice(t).marks = show;
		tracksChanged();
	}

	// Pages

	bool SequencerModel::showsPage(const int _group) const
	{
		return _group >= 0 && contains(m_shownPages, static_cast<uint8_t>(_group));
	}

	void SequencerModel::clickPage(const int _group, const bool _add)
	{
		if(_group < 0 || _group >= static_cast<int>(groups().size()))
			return;
		const auto g = static_cast<uint8_t>(_group);
		// With every track closed no page is in sight, so none is dropped: the tracks open.
		const auto closed = std::none_of(m_trackViews.begin(), m_trackViews.begin() + m_tracks,
			[](const TrackView& _v) { return _v.open; });
		if(!_add)
			m_shownPages = {g};
		else if(!showsPage(_group))
			m_shownPages.push_back(g);
		else if(!closed && m_shownPages.size() > 1)
			m_shownPages.erase(std::remove(m_shownPages.begin(), m_shownPages.end(), g), m_shownPages.end());
		tidy(m_shownPages);
		if(closed)
			toggleTrack(-1, true);
		else
			tracksChanged();
	}

	SequencerModel::Rect SequencerModel::pageTab(const int _group) const
	{
		const auto count = static_cast<int>(groups().size());
		if(_group < 0 || _group >= count)
			return {};
		constexpr float gap = 2.0f;
		const auto room = columnWidth() - 6.0f - 9.0f;	// as wide as a page's panel
		const auto w = std::min(g_pageTab, (room - gap * static_cast<float>(count - 1)) / static_cast<float>(count));
		return {timelineWidth() + 6.0f + static_cast<float>(_group) * (w + gap), g_topBar + (g_ruler - g_pageTabHeight) / 2,
			w, g_pageTabHeight};
	}

	// Pointer and values

	bool SequencerModel::lit(const int _track, const int _param) const
	{
		const auto& h = m_hover;
		if(h.kind != HitKind::Slider && h.param != _param)
			return false;
		switch(h.kind)
		{
		case HitKind::Slider:
			return contains(sliderTargets(h.track, h.param), SliderPick{_track, _param});
		case HitKind::Lane:
		{
			const auto pairs = lanePairs(h.track, h.step, h.param);
			return std::any_of(pairs.begin(), pairs.end(), [&](const Trig& _t) { return _t.track == _track; });
		}
		default:
			return false;
		}
	}

	SequencerModel::SliderState SequencerModel::sliderState(const int _track, const int _param) const
	{
		SliderState st;
		const auto kit = base(_track, _param);
		const auto picked = pickedSteps(_track);
		if(!picked.empty())
		{
			st.selected = true;
			int lo = 1000, hi = -1;
			for(const auto s : picked)
			{
				const auto l = lock(_track, s, _param);
				const auto v = l ? static_cast<int>(*l) : kit;
				if(l)
					st.locked = true;
				if(v < 0)
					continue;
				lo = std::min(lo, v);
				hi = std::max(hi, v);
			}
			if(hi >= 0)
			{
				st.lo = lo;
				st.hi = hi;
			}
			return st;
		}
		st.lo = st.hi = kit;
		return st;
	}

	std::vector<SequencerModel::PlanRow> SequencerModel::sliderPlan(const int _track, const int _param) const
	{
		std::vector<PlanRow> out;
		for(const auto& k : sliderTargets(_track, _param))
		{
			PlanRow row;
			row.track = k.track;
			row.param = k.param;
			row.steps = pickedSteps(k.track);
			if(row.steps.empty())
			{
				row.kit = base(k.track, k.param);
				if(row.kit < 0)
					continue;
			}
			for(const auto s : row.steps)
			{
				const auto v = value(k.track, s, k.param);
				row.start.push_back(v < 0 ? 64 : v);
			}
			out.push_back(std::move(row));
		}
		return out;
	}

	std::vector<SequencerModel::PlanRow> SequencerModel::lanePlan(const int _track, const int _step, const int _param) const
	{
		std::vector<PlanRow> out;
		for(const auto& t : lanePairs(_track, _step, _param))
		{
			if(out.empty() || out.back().track != t.track)
				out.push_back({t.track, {}, {}, -1, _param});
			const auto v = value(t.track, t.step, _param);
			out.back().steps.push_back(t.step);
			out.back().start.push_back(v < 0 ? 64 : v);
		}
		return out;
	}

	std::vector<std::pair<SequencerModel::Trig, int>> SequencerModel::sliderUnlocks(const int _track, const int _param) const
	{
		std::vector<std::pair<Trig, int>> out;
		for(const auto& k : sliderTargets(_track, _param))
			for(const auto s : pickedSteps(k.track))
				if(lock(k.track, s, k.param))
					out.push_back({{k.track, s}, k.param});
		return out;
	}

	// Geometry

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

	std::vector<uint8_t> SequencerModel::shown(const int _track, const std::vector<uint8_t>& _params) const
	{
		std::vector<uint8_t> out;
		for(const auto p : _params)
			if(!label(_track, p).empty())
				out.push_back(p);
		return out;
	}

	void SequencerModel::relayout()
	{
		for(int t = 0; t < m_tracks; ++t)
		{
			const auto& v = m_trackViews[static_cast<size_t>(t)];
			m_lanes[static_cast<size_t>(t)] = v.open ? shown(t, v.lanes) : std::vector<uint8_t>{};
			m_pages[static_cast<size_t>(t)] = layPages(t);

			// The notes lane spans the track's notes and two more each way, and at least g_noteSpan.
			auto& notesHeight = m_notesHeight[static_cast<size_t>(t)];
			notesHeight = 0;
			if(!hasNotes() || !v.open)
				continue;
			int lo = 128, hi = -1;
			for(int s = 0; s < steps(); ++s)
			{
				const auto n = note(t, s);
				if(n >= 0)
				{
					lo = std::min(lo, n);
					hi = std::max(hi, n);
				}
			}
			if(hi < 0)
				lo = hi = g_defaultNote;
			lo -= 2;
			hi += 2;
			while(hi - lo + 1 < g_noteSpan)
			{
				--lo;
				if(hi - lo + 1 < g_noteSpan)
					++hi;
			}
			if(lo < 0)
			{
				hi = std::min(127, hi - lo);
				lo = 0;
			}
			if(hi > 127)
			{
				lo = std::max(0, lo - (hi - 127));
				hi = 127;
			}
			m_noteLow[static_cast<size_t>(t)] = lo;
			m_noteHigh[static_cast<size_t>(t)] = hi;
			notesHeight = static_cast<float>(hi - lo + 1) * g_semitone;
		}
		// A track takes its row and lanes, or its pages where they are taller: the two sit side by side.
		const auto trackHeight = [this](const int _t, const float _row)
		{
			return std::max(_row * static_cast<float>(1 + m_lanes[static_cast<size_t>(_t)].size())
				+ marksHeight(_t) + m_notesHeight[static_cast<size_t>(_t)], pagesHeight(_t));
		};
		const auto room = rowsBottom() - rowsTop();
		auto row = g_rowMax;
		while(row > g_rowMin)
		{
			float total = 0;
			for(int t = 0; t < m_tracks; ++t)
				total += trackHeight(t, row);
			if(total <= room)
				break;
			row -= 0.5f;
		}
		m_rowHeight = row;

		m_items.clear();
		auto y = rowsTop();
		for(int t = 0; t < m_tracks; ++t)
		{
			m_rowTop[static_cast<size_t>(t)] = y;
			for(auto& page : m_pages[static_cast<size_t>(t)])
			{
				page.panel.y += y;
				for(auto& k : page.sliders)
					k.rect.y += y;
			}
			m_items.push_back({t, -1, y, row});
			auto ly = y + row;
			if(const auto mh = marksHeight(t); mh > 0)
			{
				m_items.push_back({t, g_marks, ly, mh});
				ly += mh;
			}
			if(const auto nh = m_notesHeight[static_cast<size_t>(t)]; nh > 0)
			{
				m_items.push_back({t, g_notes, ly, nh});
				ly += nh;
			}
			for(const auto p : m_lanes[static_cast<size_t>(t)])
			{
				m_items.push_back({t, p, ly, row});
				ly += row;
			}
			y += trackHeight(t, row);
			m_trackBottom[static_cast<size_t>(t)] = y;
		}
		m_contentBottom = y;
		m_scroll = std::clamp(m_scroll, 0.0f, maxScroll());

		// A slider that no longer shows is no longer picked.
		m_pickedSliders.erase(std::remove_if(m_pickedSliders.begin(), m_pickedSliders.end(),
			[&](const SliderPick& _k) { return !showsSlider(_k.track, _k.param); }), m_pickedSliders.end());
	}

	const std::vector<uint8_t>& SequencerModel::lanes(const int _track) const
	{
		static const std::vector<uint8_t> none;
		return _track >= 0 && _track < m_tracks ? m_lanes[static_cast<size_t>(_track)] : none;
	}

	float SequencerModel::rowTop(const int _track) const
	{
		if(_track < 0 || _track >= m_tracks)
			return 0.0f;
		return m_rowTop[static_cast<size_t>(_track)] - m_scroll;
	}

	float SequencerModel::trackBottom(const int _track) const
	{
		if(_track < 0 || _track >= m_tracks)
			return 0.0f;
		return m_trackBottom[static_cast<size_t>(_track)] - m_scroll;
	}

	float SequencerModel::laneTop(const int _track, const int _lane) const
	{
		return rowTop(_track) + m_rowHeight * static_cast<float>(1 + _lane) + marksHeight(_track) + notesHeight(_track);
	}

	float SequencerModel::marksHeight(const int _track) const
	{
		if(_track < 0 || _track >= m_tracks || !hasView() || !showsMarks(_track))
			return 0.0f;
		return g_markRow * static_cast<float>(markRows());
	}

	SequencerModel::Rect SequencerModel::markCell(const int _track, const int _row, const int _step) const
	{
		const auto w = stepWidth();
		const auto y = marksTop(_track) + g_markRow * static_cast<float>(_row);
		const auto inset = std::min(2.0f, w / 6);
		return {stepX(_step) + inset, y + 2.0f, w - 2 * inset, g_markRow - 3.0f};
	}

	SequencerModel::Rect SequencerModel::markAllRect(const int _track, const int _row) const
	{
		if(hasNotes())
			return {};
		const auto y = marksTop(_track) + g_markRow * static_cast<float>(_row);
		return {sliderX() + g_sliderWidth - 24.0f, y + 1.0f, 24.0f, g_markRow - 2.0f};
	}

	SequencerModel::Mark SequencerModel::markFlag(const int _row) const
	{
		static constexpr Mark mm[] = {Mark::Amp, Mark::Filter, Mark::Lfo, Mark::Slide, Mark::Swing};
		const auto row = std::clamp(_row, 0, markRows() - 1);
		return hasNotes() ? mm[row] : static_cast<Mark>(row);
	}

	bool SequencerModel::mark(const int _track, const int _step, const Mark _mark) const
	{
		if(!hasView() || _step < 0 || _step >= 64 || _track < 0 || _track >= m_tracks)
			return false;
		const auto bit = 1ull << _step;
		if(hasNotes())
		{
			const auto block = mmBlock(_mark);
			return block && (mmBits(_track, *block) & bit) != 0;
		}
		if(_mark > Mark::Swing)
			return false;
		return (md::effectiveFlags(m_view, static_cast<md::RamFlag>(_mark), _track) & bit) != 0;
	}

	bool SequencerModel::markAll(const Mark _mark) const
	{
		return hasView() && !hasNotes() && _mark <= Mark::Swing && (m_view.flagsAllOn >> static_cast<int>(_mark) & 1) != 0;
	}

	md::RamEdit SequencerModel::markEdit(const int _track, const int _step, const Mark _mark, const bool _on) const
	{
		md::RamEdit e;
		e.pattern = static_cast<uint8_t>(m_view.pattern);
		e.step = static_cast<uint8_t>(_step);
		e.on = _on;
		if(hasNotes())
		{
			if(!_on && isPart(_mark) && _step >= 0 && _step < 64
				&& (mmBits(_track, md::RamMmTrig::Note) >> _step & 1) == 0 && mark(_track, _step, _mark))
			{
				int parts = 0;
				for(const auto p : g_partMarks)
					parts += mark(_track, _step, p) ? 1 : 0;
				if(parts == 1)
					return trigEdit(_track, _step, false);
			}
			e.kind = md::RamEdit::Kind::MmTrig;
			e.track = static_cast<uint8_t>(_track);
			e.param = static_cast<uint8_t>(mmBlock(_mark).value_or(md::RamMmTrig::Slide));
			return e;
		}
		e.kind = md::RamEdit::Kind::Flag;
		e.param = static_cast<uint8_t>(_mark);
		e.track = _track < 0 || markAll(_mark) ? md::RamEdit::g_allTracks : static_cast<uint8_t>(_track);
		return e;
	}

	md::RamEdit SequencerModel::markAllEdit(const Mark _mark, const bool _on) const
	{
		md::RamEdit e;
		e.kind = md::RamEdit::Kind::FlagAll;
		e.pattern = static_cast<uint8_t>(m_view.pattern);
		e.param = static_cast<uint8_t>(_mark);
		e.on = _on;
		return e;
	}

	float SequencerModel::notesHeight(const int _track) const
	{
		return _track >= 0 && _track < m_tracks ? m_notesHeight[static_cast<size_t>(_track)] : 0.0f;
	}

	int SequencerModel::noteLow(const int _track) const
	{
		return _track >= 0 && _track < m_tracks ? m_noteLow[static_cast<size_t>(_track)] : 0;
	}

	int SequencerModel::noteHigh(const int _track) const
	{
		return _track >= 0 && _track < m_tracks ? m_noteHigh[static_cast<size_t>(_track)] : 0;
	}

	float SequencerModel::noteY(const int _track, const int _note) const
	{
		return notesTop(_track) + static_cast<float>(noteHigh(_track) - _note) * g_semitone;
	}

	int SequencerModel::noteAt(const int _track, const float _y) const
	{
		const auto n = noteHigh(_track) - static_cast<int>(std::floor((_y - notesTop(_track)) / g_semitone));
		return std::clamp(n, noteLow(_track), noteHigh(_track));
	}

	SequencerModel::Rect SequencerModel::noteRect(const int _track, const int _step) const
	{
		const auto n = note(_track, _step);
		if(n < 0 || notesHeight(_track) <= 0 || n < noteLow(_track) || n > noteHigh(_track))
			return {};
		return {stepX(_step) + 1.0f, noteY(_track, n) + 0.5f, std::max(1.0f, stepWidth() - 2.0f), g_semitone - 1.0f};
	}

	SequencerModel::Rect SequencerModel::muteRect(const int _track) const
	{
		// At the right of the lanes' sliders, the solo button's edge on theirs.
		return {sliderX() + 15.0f, rowTop(_track) + (m_rowHeight - 15.0f) / 2, 18.0f, 15.0f};
	}

	SequencerModel::Rect SequencerModel::soloRect(const int _track) const
	{
		auto r = muteRect(_track);
		r.x += 21.0f;
		return r;
	}

	float SequencerModel::columnWidth() const
	{
		// A page's panel, then room for the scroll bar.
		return 6.0f + g_slidersPerRow * (g_sliderWidth + g_sliderGap) - g_sliderGap + 6.0f + 9.0f;
	}

	float SequencerModel::laneValueY(const float _laneTop, const int _value) const
	{
		return _laneTop + laneHeight() - g_laneMargin - static_cast<float>(_value) / g_maxValue * laneTravel();
	}

	int SequencerModel::laneValueAt(const float _laneTop, const float _y) const
	{
		const auto v = (_laneTop + laneHeight() - g_laneMargin - _y) / laneTravel() * g_maxValue;
		return std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(g_maxValue));
	}

	SequencerModel::Rect SequencerModel::cell(const int _track, const int _step) const
	{
		return {stepX(_step), rowTop(_track), stepWidth(), m_rowHeight};
	}

	SequencerModel::Rect SequencerModel::trigRect(const int _track, const int _step) const
	{
		return {stepX(_step) + 1.0f, rowTop(_track) + 3.0f, std::max(1.0f, stepWidth() - 2.0f), m_rowHeight - 6.0f};
	}

	SequencerModel::Rect SequencerModel::sliderRect(const int _track, const int _lane) const
	{
		if(_lane < 0 || _lane >= static_cast<int>(lanes(_track).size()))
			return {};
		const auto h = std::min(g_sliderHeight, laneHeight() - 4.0f);
		return {sliderX(), laneTop(_track, _lane) + (laneHeight() - h) / 2, g_sliderWidth, h};
	}

	std::vector<SequencerModel::Page> SequencerModel::layPages(const int _track) const
	{
		// From the track's top: each page a panel, the pages stacked in their tabs' order. A slider sits where its knob
		// is on the machine, A to D across the top and E to H below, so a machine without some knobs leaves gaps.
		std::vector<Page> out;
		const auto& v = trackView(_track);
		if(!v.open)
			return out;
		auto y = 2.0f;
		for(const auto g : m_shownPages)
		{
			const auto ps = slots(_track, g);
			if(ps.empty())
				continue;
			Page page;
			page.group = g;
			const auto first = groups()[g].first;
			int rows = 0;
			for(const auto p : ps)
				rows = std::max(rows, (p - first) / g_slidersPerRow + 1);
			page.panel = {timelineWidth() + 6.0f, y, g_slidersPerRow * (g_sliderWidth + g_sliderGap) - g_sliderGap + 6.0f,
				g_pageRow * static_cast<float>(rows) + g_sliderGap};
			for(const auto p : ps)
			{
				const auto c = static_cast<float>((p - first) % g_slidersPerRow);
				const auto k = static_cast<float>((p - first) / g_slidersPerRow);
				page.sliders.push_back({p, {page.panel.x + 3.0f + c * (g_sliderWidth + g_sliderGap),
					y + g_sliderGap + k * g_pageRow, g_sliderWidth, g_sliderHeight}});
			}
			y = page.panel.bottom() + g_pageGap;
			out.push_back(std::move(page));
		}
		return out;
	}

	float SequencerModel::pagesHeight(const int _track) const
	{
		if(_track < 0 || _track >= m_tracks)
			return 0.0f;
		const auto& ps = m_pages[static_cast<size_t>(_track)];
		if(ps.empty())
			return 0.0f;
		return ps.back().panel.bottom() + 2.0f - ps.front().panel.y + 2.0f;
	}

	std::vector<SequencerModel::Page> SequencerModel::pages(const int _track) const
	{
		if(_track < 0 || _track >= m_tracks)
			return {};
		auto out = m_pages[static_cast<size_t>(_track)];
		for(auto& page : out)
		{
			page.panel.y -= m_scroll;
			for(auto& k : page.sliders)
				k.rect.y -= m_scroll;
		}
		return out;
	}

	float SequencerModel::maxScroll() const
	{
		return std::max(0.0f, m_contentBottom - rowsBottom());
	}

	void SequencerModel::scrollBy(const float _dy)
	{
		m_scroll = std::clamp(m_scroll + _dy, 0.0f, maxScroll());
	}

	SequencerModel::Rect SequencerModel::scrollTrack() const
	{
		if(maxScroll() <= 0)
			return {};
		return {m_width - 6.0f, rowsTop() + 2.0f, 3.0f, rowsBottom() - rowsTop() - 4.0f};
	}

	SequencerModel::Rect SequencerModel::scrollThumb() const
	{
		const auto track = scrollTrack();
		if(track.empty())
			return {};
		const auto room = rowsBottom() - rowsTop();
		const auto content = m_contentBottom - rowsTop();
		const auto h = std::max(24.0f, track.h * room / content);
		return {track.x, track.y + m_scroll / maxScroll() * (track.h - h), track.w, h};
	}

	SequencerModel::Rect SequencerModel::playButton() const
	{
		return {132.0f, 10.0f, 32.0f, 24.0f};
	}

	SequencerModel::Rect SequencerModel::panelButton() const
	{
		return {m_width - 16.0f - 64.0f, 10.0f, 64.0f, 24.0f};
	}

	SequencerModel::Rect SequencerModel::redoButton() const
	{
		const auto panel = panelButton();
		return {panel.x - 10.0f - 28.0f, panel.y, 28.0f, panel.h};
	}

	SequencerModel::Rect SequencerModel::undoButton() const
	{
		auto r = redoButton();
		r.x -= r.w + 4.0f;
		return r;
	}

	SequencerModel::Rect SequencerModel::autoSaveButton() const
	{
		const auto undo = undoButton();
		return {undo.x - 12.0f - 42.0f, undo.y, 42.0f, undo.h};
	}

	SequencerModel::Rect SequencerModel::saveKitButton() const
	{
		const auto side = autoSaveButton();
		return {side.x - 1.0f - 66.0f, side.y, 66.0f, side.h};
	}

	SequencerModel::Hit SequencerModel::hitTest(const float _x, const float _y) const
	{
		Hit hit;
		if(m_menu)
		{
			Rect r, marks;
			const auto columns = menuLayout(r, &marks);
			if(!r.contains(_x, _y))
			{
				hit.kind = HitKind::MenuOutside;
				return hit;
			}
			hit.kind = HitKind::MenuInside;
			hit.track = m_menu->track;
			if(marks.contains(_x, _y))
			{
				hit.kind = HitKind::MenuMarks;
				return hit;
			}
			for(const auto& c : columns)
			{
				for(const auto& item : c.items)
				{
					if(!item.row.contains(_x, _y))
						continue;
					hit.kind = HitKind::MenuToggle;
					hit.param = item.param;
					return hit;
				}
			}
			return hit;
		}

		if(m_patternsOpen)
			return patternsHit(_x, _y);
		if(m_speedsOpen)
			return speedsHit(_x, _y);
		if(m_machinesTrack >= 0)
			return machinesHit(_x, _y);
		if(m_coloursTrack >= 0)
			return coloursHit(_x, _y);

		if(_y < g_topBar)
		{
			if(playButton().contains(_x, _y))
				hit.kind = HitKind::PlayButton;
			else if(panelButton().contains(_x, _y))
				hit.kind = HitKind::PanelButton;
			else if(undoButton().contains(_x, _y))
				hit.kind = HitKind::UndoButton;
			else if(redoButton().contains(_x, _y))
				hit.kind = HitKind::RedoButton;
			else if(saveKitButton().contains(_x, _y))
				hit.kind = HitKind::SaveKit;
			else if(autoSaveButton().contains(_x, _y))
				hit.kind = HitKind::AutoSave;
			else
				hit = patternsBarHit(_x, _y);
			return hit;
		}
		if(_y >= m_height || !hasView())
			return hit;

		// The ruler's row, for every track: the triangle opens or closes them all, the sliders icon opens the menu for
		// all, the tabs pick the pages all the open ones show.
		if(_y < rowsTop())
		{
			if(_x < 24.0f)
				hit.kind = HitKind::Fold;
			else if(_x >= soloRect(0).right() + 1.0f && _x < timelineWidth())
			{
				hit.kind = HitKind::Choice;
				hit.bottom = rowsTop();
			}
			else
			{
				for(int g = 0; g < static_cast<int>(groups().size()); ++g)
				{
					if(!pageTab(g).contains(_x, _y))
						continue;
					hit.kind = HitKind::PageTab;
					hit.group = g;
				}
			}
			return hit;
		}

		// The pages' column.
		if(_x >= timelineWidth())
		{
			for(int t = 0; t < m_tracks; ++t)
			{
				if(_y < rowTop(t) || _y >= trackBottom(t))
					continue;
				for(const auto& page : pages(t))
				{
					for(const auto& k : page.sliders)
					{
						if(!k.rect.contains(_x, _y))
							continue;
						hit.kind = HitKind::Slider;
						hit.track = t;
						hit.param = k.param;
						return hit;
					}
				}
				return hit;
			}
			return hit;
		}

		for(const auto& item : m_items)
		{
			const auto y = item.y - m_scroll;
			if(_y < y || _y >= y + item.h)
				continue;
			hit.track = item.track;
			const auto inSteps = _x >= g_gutter && _x < g_gutter + stepsWidth();
			const auto inColumn = _x >= g_gutter + stepsWidth() && _x < timelineWidth();	// buttons and lanes' sliders
			const auto step = std::clamp(static_cast<int>((_x - g_gutter) / stepWidth()), 0, steps() - 1);
			if(item.param == -1)
			{
				if(_x < 24.0f)
					hit.kind = HitKind::Fold;
				else if(machineButton(item.track).contains(_x, _y))
					hit.kind = HitKind::Machine;
				else if(_x < g_gutter)
					hit.kind = HitKind::Name;
				else if(inSteps)
				{
					hit.kind = HitKind::Cell;
					hit.step = step;
				}
				else if(muteRect(item.track).contains(_x, _y))
					hit.kind = HitKind::Mute;
				else if(soloRect(item.track).contains(_x, _y))
					hit.kind = HitKind::Solo;
				else if(inColumn && _x >= soloRect(item.track).right() + 1.0f)
				{
					hit.kind = HitKind::Choice;
					hit.bottom = y + item.h;
				}
				else
					hit = {};
				return hit;
			}
			if(item.param == g_marks)
			{
				const auto row = std::clamp(static_cast<int>((_y - y) / g_markRow), 0, markRows() - 1);
				hit.param = static_cast<int>(markFlag(row));
				if(inSteps)
				{
					hit.kind = HitKind::Mark;
					hit.step = step;
				}
				else if(markAllRect(item.track, row).contains(_x, _y))
					hit.kind = HitKind::MarkAll;
				else
					hit = {};
				return hit;
			}
			if(item.param == g_notes)
			{
				if(inSteps)
				{
					hit.kind = HitKind::Note;
					hit.step = step;
					hit.param = noteAt(item.track, _y);
				}
				else
					hit = {};
				return hit;
			}
			hit.param = item.param;
			if(inSteps && trig(item.track, step))
			{
				hit.kind = HitKind::Lane;
				hit.step = step;
			}
			else if(inColumn)
				hit.kind = HitKind::Slider;
			else
				hit = {};
			return hit;
		}
		return hit;
	}

	// Undo

	SequencerModel::StepState SequencerModel::stepState(const int _track, const int _step) const
	{
		StepState s;
		if(_step < 0 || _step >= 64)
			return s;
		// Track -1: the MD's pattern-wide marks.
		const auto bit = 1ull << _step;
		for(int f = 0; f < static_cast<int>(Mark::Count); ++f)
		{
			const auto mark = static_cast<Mark>(f);
			bool on;
			if(_track < 0)
				on = mark <= Mark::Swing && (m_view.flagsAll[static_cast<size_t>(f)] & bit) != 0;
			else if(hasNotes())
				on = mmBlock(mark) && (mmBits(_track, *mmBlock(mark)) & bit) != 0;
			else
				on = mark <= Mark::Swing && (m_view.flags[static_cast<size_t>(f)][static_cast<size_t>(_track)] & bit) != 0;
			if(on)
				s.marks |= bitOf(mark);
		}
		if(_track < 0)
			return s;
		s.trig = trig(_track, _step);
		if(s.trig && hasNotes())
		{
			s.note = note(_track, _step);
			s.noteTrig = (mmBits(_track, md::RamMmTrig::Note) & bit) != 0;
		}
		for(int r = 0; r < m_view.rowCount; ++r)
		{
			const auto& row = m_view.rows[static_cast<size_t>(r)];
			const auto v = row.values[static_cast<size_t>(_step)];
			if(row.track == _track && v != g_none)
				s.locks.emplace_back(row.param, v);
		}
		std::sort(s.locks.begin(), s.locks.end());
		return s;
	}

	void SequencerModel::recordEdit(const md::RamEdit& _edit)
	{
		using Kind = md::RamEdit::Kind;
		const auto mmMarkEdit = _edit.kind == Kind::MmTrig && mmMark(_edit.param).has_value();
		if(!hasView() || _edit.pattern != m_view.pattern || (_edit.kind != Kind::Trig && _edit.kind != Kind::Lock
			&& _edit.kind != Kind::Unlock && _edit.kind != Kind::Flag && _edit.kind != Kind::Note && !mmMarkEdit))
			return;
		if(!m_change)
			m_change = Change{m_view.pattern, {}, {}, {}};
		const int track = _edit.track == md::RamEdit::g_allTracks ? -1 : _edit.track;
		const int step = _edit.step;
		auto& steps = m_change->steps;
		auto it = std::find_if(steps.begin(), steps.end(), [&](const StepChange& _c)
		{
			return _c.track == track && _c.step == step;
		});
		if(it == steps.end())
		{
			// The first edit of the gesture here: what the step was, as the board last saw it.
			const auto before = stepState(track, step);
			steps.push_back({track, step, before, before});
			it = steps.end() - 1;
		}
		// What the step becomes, as the machine does it: a trig taken away takes its locks, and a lock needs a trig.
		auto& after = it->after;
		const auto param = _edit.param;
		const auto lockAt = std::find_if(after.locks.begin(), after.locks.end(), [&](const std::pair<uint8_t, uint8_t>& _l)
		{
			return _l.first == param;
		});
		switch(_edit.kind)
		{
		case md::RamEdit::Kind::Trig:
			if(!_edit.on)
			{
				// Slide and swing stay; the trig's parts go with it.
				const auto marks = static_cast<uint8_t>(after.marks & ~g_parts);
				after = {};
				after.marks = marks;
			}
			else
			{
				after.trig = true;
				if(hasNotes())
				{
					after.note = _edit.note == g_none ? -1 : _edit.note;
					after.noteTrig = true;
					after.marks |= g_parts;
				}
			}
			break;
		case md::RamEdit::Kind::Note:
			if(after.trig)
				after.note = _edit.value;
			break;
		case md::RamEdit::Kind::Lock:
			if(!after.trig)
				break;
			if(lockAt != after.locks.end())
				lockAt->second = _edit.value;
			else
			{
				after.locks.emplace_back(param, _edit.value);
				std::sort(after.locks.begin(), after.locks.end());
			}
			break;
		case md::RamEdit::Kind::Unlock:
			if(lockAt != after.locks.end())
				after.locks.erase(lockAt);
			break;
		case md::RamEdit::Kind::Flag:
		case md::RamEdit::Kind::MmTrig:
		{
			const auto mark = _edit.kind == md::RamEdit::Kind::MmTrig ? *mmMark(_edit.param) : static_cast<Mark>(_edit.param);
			if(_edit.on)
				after.marks |= bitOf(mark);
			else
				after.marks &= static_cast<uint8_t>(~bitOf(mark));
			// A part alone is a trig; with none left, only a note trig keeps the step's.
			if(hasNotes() && isPart(mark))
				after.trig = after.noteTrig || (after.marks & g_parts) != 0;
			break;
		}
		default:
			break;
		}
	}

	void SequencerModel::recordKit(const int _track, const int _param, const int _value)
	{
		if(!hasView())
			return;
		if(!m_change)
			m_change = Change{m_view.pattern, {}, {}, {}};
		auto& kits = m_change->kits;
		const auto it = std::find_if(kits.begin(), kits.end(), [&](const KitChange& _k)
		{
			return _k.track == _track && _k.param == _param;
		});
		if(it == kits.end())
			kits.push_back({_track, _param, base(_track, _param), _value});
		else
			it->after = _value;
	}

	template<typename F> void SequencerModel::forEachKitSetting(F&& _f) const
	{
		// The MM's pages up to its third LFO, the MD's three.
		const auto params = hasNotes() ? 56 : 24;
		for(int t = 0; t < m_tracks; ++t)
		{
			for(int p = 0; p < params; ++p)
				_f(t, p);
			if(!hasNotes())
				for(int i = 0; i < static_cast<int>(m_view.kit.lfos[0].size()); ++i)
					_f(t, g_lfoSetting + i);
		}
		if(!hasNotes())
			for(int i = 0; i < static_cast<int>(m_view.kit.effects.size()); ++i)
				_f(-1, i);
	}

	int SequencerModel::kitSetting(const md::RamKitView& _kit, const int _track, const int _param)
	{
		if(_track < 0)
			return _kit.effects[static_cast<size_t>(_param)];
		if(_param >= g_lfoSetting)
			return _kit.lfos[static_cast<size_t>(_track)][static_cast<size_t>(_param - g_lfoSetting)];
		return _kit.params[static_cast<size_t>(_track)][static_cast<size_t>(_param)];
	}

	void SequencerModel::recordMachine(const int _track, const int _machine)
	{
		endChange();
		const auto before = machineId(_track);
		if(before < 0 || before == _machine)
			return;
		pushChange({m_view.pattern, {}, {}, MachineChange{_track, before, _machine, m_view.kit, {}, false}});
	}

	void SequencerModel::watchMachines()
	{
		// All a machine moves, it moves as it comes on.
		for(auto& change : m_undo)
		{
			if(!change.machine || change.machine->seen || machineId(change.machine->track) != change.machine->after)
				continue;
			auto& c = *change.machine;
			c.seen = true;
			forEachKitSetting([&](const int _track, const int _param)
			{
				const auto was = kitSetting(c.kit, _track, _param);
				if((_track != c.track || _param >= 8) && was <= 127 && kitSetting(m_view.kit, _track, _param) != was)
					c.moved.push_back({_track, _param, was});
			});
		}
	}

	std::vector<SequencerModel::KitSet> SequencerModel::kitRepairs(const MachineRestore& _restored) const
	{
		std::vector<KitSet> out;
		if(!hasView() || !_restored.undone)
			return out;
		forEachKitSetting([&](const int _track, const int _param)
		{
			const auto is = kitSetting(m_view.kit, _track, _param);
			const auto was = kitSetting(_restored.kit, _track, _param);
			if(is == was || was > 127)
				return;
			// What was set otherwise since, not on the board, stays so; only what the machine moved goes back.
			const auto sent = std::any_of(_restored.sets.begin(), _restored.sets.end(), [&](const KitSet& _s)
			{
				return _s.track == _track && _s.param == _param;
			});
			if(sent || is != kitSetting(_restored.now, _track, _param))
				out.push_back({_track, _param, was});
		});
		return out;
	}

	void SequencerModel::pushChange(Change&& _change)
	{
		m_undo.push_back(std::move(_change));
		if(m_undo.size() > g_undoDepth)
			m_undo.erase(m_undo.begin());
		m_redo.clear();
	}

	void SequencerModel::endChange()
	{
		if(!m_change)
			return;
		auto change = std::move(*m_change);
		m_change.reset();
		// What the gesture left as it was is no step of its own.
		auto& steps = change.steps;
		steps.erase(std::remove_if(steps.begin(), steps.end(), [](const StepChange& _c) { return _c.before == _c.after; }),
			steps.end());
		auto& kits = change.kits;
		kits.erase(std::remove_if(kits.begin(), kits.end(), [](const KitChange& _k)
		{
			return _k.before == _k.after || _k.before < 0;
		}), kits.end());
		if(steps.empty() && kits.empty())
			return;
		pushChange(std::move(change));
	}

	bool SequencerModel::canUndo() const
	{
		return hasView() && !m_undo.empty() && m_undo.back().pattern == m_view.pattern;
	}

	bool SequencerModel::canRedo() const
	{
		return hasView() && !m_redo.empty() && m_redo.back().pattern == m_view.pattern;
	}

	SequencerModel::Restore SequencerModel::undo()
	{
		endChange();
		if(!canUndo())
			return {};
		auto change = std::move(m_undo.back());
		m_undo.pop_back();
		auto out = restore(change, true);
		m_redo.push_back(std::move(change));
		return out;
	}

	SequencerModel::Restore SequencerModel::redo()
	{
		endChange();
		if(!canRedo())
			return {};
		auto change = std::move(m_redo.back());
		m_redo.pop_back();
		auto out = restore(change, false);
		m_undo.push_back(std::move(change));
		return out;
	}

	SequencerModel::Restore SequencerModel::restore(const Change& _change, const bool _undo) const
	{
		// From the step's state after (or before) to the other, by the edits the board sends anyway. They go from the
		// state kept, not from what the board shows, which may not have caught up with the last undo yet.
		Restore out;
		if(_change.machine)
		{
			const auto& c = *_change.machine;
			MachineRestore machine{c.track, _undo ? c.before : c.after, {}, _undo, c.kit, m_view.kit};
			if(_undo)
			{
				for(int p = 0; p < 8; ++p)
					if(const auto was = kitSetting(c.kit, c.track, p); was <= 127)
						machine.sets.push_back({c.track, p, was});
				machine.sets.insert(machine.sets.end(), c.moved.begin(), c.moved.end());
			}
			out.machine = std::move(machine);
		}
		for(const auto& c : _change.steps)
		{
			const auto& from = _undo ? c.after : c.before;
			const auto& to = _undo ? c.before : c.after;
			md::RamEdit edit;
			edit.pattern = static_cast<uint8_t>(_change.pattern);
			edit.track = static_cast<uint8_t>(c.track);
			edit.step = static_cast<uint8_t>(c.step);
			// Marks other than the trig's parts, which stay whatever happens to the trig.
			for(int f = 0; f < static_cast<int>(Mark::Count); ++f)
			{
				const auto mark = static_cast<Mark>(f);
				const auto on = (to.marks & bitOf(mark)) != 0;
				if(isPart(mark) || ((from.marks & bitOf(mark)) != 0) == on)
					continue;
				auto m = markEdit(c.track, c.step, mark, on);
				m.pattern = edit.pattern;
				if(!hasNotes())
					m.track = c.track < 0 ? md::RamEdit::g_allTracks : static_cast<uint8_t>(c.track);
				out.edits.push_back(m);
			}
			if(c.track < 0)
				continue;
			const auto sendTrig = [&](const bool _on, const int _note)
			{
				edit.kind = md::RamEdit::Kind::Trig;
				edit.on = _on;
				edit.note = static_cast<uint8_t>(_note >= 0 ? _note : hasNotes() ? g_none : g_defaultNote);
				out.edits.push_back(edit);
			};
			if(!to.trig)
			{
				if(from.trig)
					sendTrig(false, -1);
				continue;
			}
			// What the step holds as the edits go: whether from's locks are still there, the trig's parts and its note.
			// A note edit sets a note but cannot take one away; a trig set or taken away does that.
			auto kept = from.trig;
			auto parts = static_cast<uint8_t>(from.marks & g_parts);
			auto note = from.trig ? from.note : -1;
			// On the MM parts placed alone have no note trig: one that has goes first, as does a note to take away.
			const auto partsAlone = hasNotes() && !to.noteTrig;
			if(partsAlone && from.trig && (from.noteTrig || (to.note < 0 && note >= 0)))
			{
				sendTrig(false, -1);
				kept = false;
				parts = 0;
				note = -1;
			}
			if(!partsAlone && (!kept || (hasNotes() && (!from.noteTrig || (to.note < 0 && note >= 0)))))
			{
				sendTrig(true, to.note);
				parts = g_parts;
				note = to.note;
			}
			if(hasNotes())
			{
				for(const auto p : g_partMarks)
				{
					const auto on = (to.marks & bitOf(p)) != 0;
					if(((parts & bitOf(p)) != 0) == on)
						continue;
					edit.kind = md::RamEdit::Kind::MmTrig;
					edit.param = static_cast<uint8_t>(*mmBlock(p));
					edit.on = on;
					out.edits.push_back(edit);
				}
				if(to.note >= 0 && note != to.note)
				{
					edit.kind = md::RamEdit::Kind::Note;
					edit.value = static_cast<uint8_t>(to.note);
					out.edits.push_back(edit);
				}
			}
			const auto value = [](const StepState& _s, const uint8_t _param) -> int
			{
				for(const auto& l : _s.locks)
					if(l.first == _param)
						return l.second;
				return -1;
			};
			for(const auto& l : to.locks)
			{
				if(kept && value(from, l.first) == l.second)
					continue;
				edit.kind = md::RamEdit::Kind::Lock;
				edit.param = l.first;
				edit.value = l.second;
				out.edits.push_back(edit);
			}
			if(!kept)
				continue;
			for(const auto& l : from.locks)
			{
				if(value(to, l.first) >= 0)
					continue;
				edit.kind = md::RamEdit::Kind::Unlock;
				edit.param = l.first;
				out.edits.push_back(edit);
			}
		}
		for(const auto& k : _change.kits)
			out.kits.push_back({k.track, k.param, _undo ? k.before : k.after});
		return out;
	}

	// Copy, paste and moving

	std::optional<std::vector<md::RamEdit>> SequencerModel::placeEdits(const std::vector<Placed>& _place,
		const std::vector<Trig>& _clear) const
	{
		Change change;
		change.pattern = m_view.pattern;
		const auto at = [&](const int _track, const int _step) -> StepChange&
		{
			for(auto& c : change.steps)
				if(c.track == _track && c.step == _step)
					return c;
			const auto now = stepState(_track, _step);
			change.steps.push_back({_track, _step, now, now});
			return change.steps.back();
		};
		for(const auto& c : _clear)
			at(c.track, c.step).after = {};
		for(const auto& p : _place)
		{
			if(p.track < 0 || p.track >= m_tracks || p.step < 0 || p.step >= steps() || !p.state.trig)
				continue;
			auto& after = at(p.track, p.step).after;
			after = p.state;
			if(!hasNotes())
				after.note = -1;
			else
				after.marks &= static_cast<uint8_t>(~1);
			// Locks on knobs the track's machine does not have stay behind, when it is another track than their own. The
			// kit is the one loaded, which need not be the shown pattern's, so on their own track it has no say.
			if(p.from == p.track)
				continue;
			after.locks.erase(std::remove_if(after.locks.begin(), after.locks.end(),
				[&](const std::pair<uint8_t, uint8_t>& _l) { return label(p.track, _l.first).empty(); }), after.locks.end());
		}

		// A parameter locked on a track for the first time takes a lock row of its own.
		std::vector<std::pair<int, int>> rows;
		for(int r = 0; r < m_view.rowCount; ++r)
			rows.emplace_back(m_view.rows[static_cast<size_t>(r)].track, m_view.rows[static_cast<size_t>(r)].param);
		const auto used = static_cast<int>(rows.size());
		for(const auto& c : change.steps)
		{
			for(const auto& l : c.after.locks)
			{
				const std::pair<int, int> row{c.track, l.first};
				if(std::find(rows.begin(), rows.end(), row) == rows.end())
					rows.push_back(row);
			}
		}
		if(static_cast<int>(rows.size()) > used && static_cast<int>(rows.size()) > m_layout.lockRows)
			return std::nullopt;
		return restore(change, false).edits;
	}

	bool SequencerModel::copySelection()
	{
		if(m_picked.empty())
			return false;
		auto t0 = m_tracks, s0 = 64;
		for(const auto& p : m_picked)
		{
			t0 = std::min(t0, p.track);
			s0 = std::min(s0, p.step);
		}
		m_clipboard.clear();
		m_copiedAt = {t0, s0};
		for(const auto& p : m_picked)
			m_clipboard.push_back({p.track - t0, p.step - s0, stepState(p.track, p.step), p.track});
		return true;
	}

	std::optional<SequencerModel::Trig> SequencerModel::pasteAt() const
	{
		if(m_clipboard.empty() || !hasView())
			return std::nullopt;
		if(m_cursor)
			return m_cursor;
		// Past the end of a shorter pattern, its first step.
		return Trig{m_copiedAt.track, m_copiedAt.step < steps() ? m_copiedAt.step : 0};
	}

	std::optional<std::vector<md::RamEdit>> SequencerModel::pasteEdits()
	{
		const auto at = pasteAt();
		if(!at)
			return std::vector<md::RamEdit>{};
		std::vector<Placed> place;
		std::vector<Trig> landed;
		auto width = 0;
		for(const auto& c : m_clipboard)
		{
			const Placed p{at->track + c.track, at->step + c.step, c.state, c.from};
			place.push_back(p);
			width = std::max(width, c.step + 1);
			if(p.track < m_tracks && p.step < steps())
				landed.push_back({p.track, p.step});
		}
		auto edits = placeEdits(place, {});
		if(!edits)
			return std::nullopt;
		clearSelection();
		m_pendingPick = landed;
		m_cursor = at;
		const auto next = at->step + (width + 3) / 4 * 4;
		if(next < steps())
			m_cursor->step = next;
		return edits;
	}

	std::vector<md::RamEdit> SequencerModel::deleteEdits()
	{
		std::vector<md::RamEdit> edits;
		for(const auto& p : m_picked)
			edits.push_back(trigEdit(p.track, p.step, false));
		clearSelection();
		return edits;
	}

	void SequencerModel::clampMove(int& _tracks, int& _steps) const
	{
		if(m_picked.empty())
		{
			_tracks = _steps = 0;
			return;
		}
		auto t0 = m_tracks, t1 = -1, s0 = 64, s1 = -1;
		for(const auto& p : m_picked)
		{
			t0 = std::min(t0, p.track);
			t1 = std::max(t1, p.track);
			s0 = std::min(s0, p.step);
			s1 = std::max(s1, p.step);
		}
		_tracks = std::clamp(_tracks, -t0, m_tracks - 1 - t1);
		_steps = std::clamp(_steps, -s0, steps() - 1 - s1);
	}

	std::optional<std::vector<md::RamEdit>> SequencerModel::moveEdits(int _tracks, int _steps, const bool _copy)
	{
		clampMove(_tracks, _steps);
		if(_tracks == 0 && _steps == 0)
			return std::vector<md::RamEdit>{};
		std::vector<Placed> place;
		std::vector<Trig> landed;
		for(const auto& p : m_picked)
		{
			place.push_back({p.track + _tracks, p.step + _steps, stepState(p.track, p.step), p.track});
			landed.push_back({p.track + _tracks, p.step + _steps});
		}
		auto edits = placeEdits(place, _copy ? std::vector<Trig>{} : m_picked);
		if(!edits)
			return std::nullopt;
		clearSelection();
		m_pendingPick = landed;
		m_cursor = landed.front();
		return edits;
	}

	// Patterns

	int SequencerModel::playStep() const
	{
		// Unknown, the machine's pattern is taken to be the one shown.
		if(!m_playing || (m_machinePattern >= 0 && (m_view.pattern != m_machinePattern || !m_follow)))
			return -1;
		return m_step;
	}

	void SequencerModel::setMachinePattern(const int _pattern)
	{
		if(_pattern == m_machinePattern || _pattern < 0 || _pattern >= g_patterns)
			return;
		// A cue is reached, or put aside by a pattern chosen on the machine.
		if(m_machinePattern >= 0)
			m_cued = -1;
		m_machinePattern = _pattern;
		if(_pattern == m_shownPattern)
			m_follow = true;
		if(m_follow)
			m_shownPattern = _pattern;
	}

	void SequencerModel::showPattern(const int _pattern)
	{
		if(_pattern < 0 || _pattern >= g_patterns)
			return;
		m_shownPattern = _pattern;
		m_follow = _pattern == m_machinePattern;
		m_patternsOpen = false;
	}

	int SequencerModel::watchedPattern() const
	{
		return m_follow || m_shownPattern < 0 ? md::RamBridge::g_watchPlaying : m_shownPattern;
	}

	void SequencerModel::cue(const int _pattern)
	{
		if(_pattern < 0 || _pattern >= g_patterns)
			return;
		m_cued = _pattern == m_machinePattern ? -1 : _pattern;
	}

	void SequencerModel::openPatterns()
	{
		closePopups();
		m_patternsOpen = true;
	}

	void SequencerModel::openSpeeds()
	{
		if(!hasView())
			return;
		closePopups();
		m_speedsOpen = true;
	}

	SequencerModel::Rect SequencerModel::speedsRect() const
	{
		const auto b = speedBox();
		return {b.x, g_topBar + 2.0f, std::max(b.w, 64.0f), 2 * g_menuPad + g_speedRow * static_cast<float>(speeds())};
	}

	SequencerModel::Rect SequencerModel::speedCell(const int _speed) const
	{
		if(_speed < 0 || _speed >= speeds())
			return {};
		const auto r = speedsRect();
		return {r.x + g_menuPad, r.y + g_menuPad + g_speedRow * static_cast<float>(_speed), r.w - 2 * g_menuPad, g_speedRow};
	}

	SequencerModel::Hit SequencerModel::speedsHit(const float _x, const float _y) const
	{
		Hit hit;
		if(!speedsRect().contains(_x, _y))
		{
			hit.kind = HitKind::MenuOutside;
			return hit;
		}
		hit.kind = HitKind::MenuInside;
		for(int k = 0; k < speeds(); ++k)
		{
			if(!speedCell(k).contains(_x, _y))
				continue;
			hit.kind = HitKind::SpeedCell;
			hit.param = k;
			break;
		}
		return hit;
	}

	SequencerModel::Rect SequencerModel::followButton() const
	{
		if(m_follow || m_machinePattern < 0)
			return {};
		return {saveKitButton().x - 12.0f - 56.0f, 10.0f, 56.0f, 24.0f};
	}

	SequencerModel::Rect SequencerModel::accentBox() const
	{
		if(hasNotes())
			return {};
		return {564.0f, 10.0f, 66.0f, 24.0f};
	}

	const char* SequencerModel::speedName(const int _speed)
	{
		static const char* const names[] = {"1x", "2x", "3/4x", "3/2x"};
		return _speed >= 0 && _speed < 4 ? names[_speed] : "1x";
	}

	int SequencerModel::accent() const
	{
		return hasView() ? (m_view.accentAmount * 15 + 63) / 127 : 0;
	}

	md::RamEdit SequencerModel::speedEdit(const int _speed) const
	{
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::TempoMultiplier;
		edit.pattern = static_cast<uint8_t>(std::max(m_view.pattern, 0));
		edit.value = static_cast<uint8_t>(std::clamp(_speed, 0, speeds() - 1));
		return edit;
	}

	md::RamEdit SequencerModel::swingEdit(const int _percent) const
	{
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::Swing;
		edit.pattern = static_cast<uint8_t>(std::max(m_view.pattern, 0));
		edit.value = static_cast<uint8_t>(std::clamp(_percent, 50, 80));
		return edit;
	}

	md::RamEdit SequencerModel::accentEdit(const int _level) const
	{
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::AccentAmount;
		edit.pattern = static_cast<uint8_t>(std::max(m_view.pattern, 0));
		edit.value = md::RamBridge::mdAccentValue(std::clamp(_level, 0, 15));
		return edit;
	}

	void SequencerModel::openMachines(const int _track)
	{
		if(_track < 0 || _track >= m_tracks || !hasView())
			return;
		closePopups();
		m_machinesTrack = _track;
	}

	int SequencerModel::machineId(const int _track) const
	{
		if(!hasView() || _track < 0 || _track >= m_tracks)
			return -1;
		return m_view.kit.machines[static_cast<size_t>(_track)];
	}

	SequencerModel::Rect SequencerModel::machineButton(const int _track) const
	{
		if(_track < 0 || _track >= m_tracks || !hasView())
			return {};
		return {25.0f, rowTop(_track) + 3.0f, g_gutter - 4.0f - 25.0f, m_rowHeight - 6.0f};
	}

	namespace
	{
		struct MachineName
		{
			int id;
			std::string label;
		};
		struct MachineGroup
		{
			const char* name;
			std::vector<MachineName> machines;
			int perRow;	// cells to a row; a number's cells are narrow
		};
		struct DrumMachine
		{
			int id;
			int row;	// in g_drumRows
			int column;	// in g_drumColumns
			const char* label;
		};

		// The MD's drums, by instrument and family; in a slot, a variant's own name.
		constexpr const char* g_drumRows[] = {"Bass drum", "Snare drum", "Tom", "Hihat", "Cymbal", "Clap", "Rim shot",
			"Cowbell", "Percussion"};
		constexpr std::pair<const char*, const char*> g_drumColumns[] = {{"TRX", "analog"}, {"EFM", "FM"},
			{"E12", "sampled"}, {"PI", "physical"}};
		const std::vector<DrumMachine>& drumMachines()
		{
			static const std::vector<DrumMachine> drums{
				{16, 0, 0, "BD"}, {28, 0, 0, "B2"}, {17, 1, 0, "SD"}, {18, 2, 0, "Tom"}, {27, 2, 0, "Congas"},
				{22, 3, 0, "Closed"}, {23, 3, 0, "Open"}, {24, 4, 0, "Cymbal"}, {19, 5, 0, "Clap"}, {20, 6, 0, "Rim"},
				{21, 7, 0, "Cowbell"}, {25, 8, 0, "Maracas"}, {26, 8, 0, "Claves"},
				{32, 0, 1, "BD"}, {33, 1, 1, "SD"}, {34, 2, 1, "Tom"}, {38, 3, 1, "Hihat"}, {39, 4, 1, "Cymbal"},
				{35, 5, 1, "Clap"}, {36, 6, 1, "Rim"}, {37, 7, 1, "Cowbell"},
				{48, 0, 2, "BD"}, {49, 1, 2, "SD"}, {59, 1, 2, "Brushed"}, {51, 2, 2, "Low"}, {50, 2, 2, "High"},
				{55, 3, 2, "Closed"}, {56, 3, 2, "Open"}, {57, 4, 2, "Ride"}, {58, 4, 2, "Crash"}, {52, 5, 2, "Clap"},
				{53, 6, 2, "Rim"}, {54, 7, 2, "Cowbell"}, {63, 8, 2, "Bongo"}, {60, 8, 2, "Tambourine"},
				{61, 8, 2, "Triangle"}, {62, 8, 2, "Shaker"},
				{64, 0, 3, "BD"}, {65, 1, 3, "SD"}, {66, 2, 3, "Tom"}, {72, 3, 3, "Hihat"}, {70, 4, 3, "Ride"},
				{71, 4, 3, "Crash"}, {69, 6, 3, "Rim"}, {68, 8, 3, "Maracas"}, {67, 8, 3, "Metallica"}};
			return drums;
		}

		std::vector<MachineName> numbered(const int _first, const int _count, const int _from = 1)
		{
			std::vector<MachineName> out;
			for(int i = 0; i < _count; ++i)
				out.push_back({_first + i, std::to_string(_from + i)});
			return out;
		}

		// The MD's other machines. Its table also has machines of later OSes (GND-SW, GND-PU, the NFX, TRX-S2,
		// INP-CA/CB) that 1.63 shows as an empty track: they are left out.
		const std::vector<MachineGroup>& mdOtherMachines()
		{
			static const std::vector<MachineGroup> groups = []
			{
				std::vector<MachineGroup> g;
				g.push_back({"Basic", {{0, "None"}, {1, "Sine"}, {2, "Noise"}, {3, "Impulse"}}, 6});
				g.push_back({"Inputs", {{80, "Gate A"}, {81, "Gate B"}, {82, "Follower A"}, {83, "Follower B"},
					{84, "Envelope A"}, {85, "Envelope B"}}, 6});
				g.push_back({"Control", {{112, "All"}, {113, "8 params"}, {120, "Echo"}, {121, "Reverb"}, {122, "EQ"},
					{123, "Dynamix"}}, 6});
				g.push_back({"MIDI", numbered(96, 16), 16});
				auto rom = numbered(128, 32);
				const auto more = numbered(168, 16, 33);
				rom.insert(rom.end(), more.begin(), more.end());
				g.push_back({"ROM", rom, 16});
				g.push_back({"RAM", {{160, "Rec 1"}, {161, "Rec 2"}, {164, "Rec 3"}, {165, "Rec 4"}, {162, "Play 1"},
					{163, "Play 2"}, {166, "Play 3"}, {167, "Play 4"}}, 4});
				return g;
			}();
			return groups;
		}

		const std::vector<MachineGroup>& mmMachines()
		{
			static const std::vector<MachineGroup> groups{
				{"Ground", {{0, "Ground"}, {1, "Sine"}, {2, "Noise"}}, 4},
				{"SID", {{3, "6581"}}, 4},
				{"Superwave", {{4, "Saw"}, {5, "Pulse"}, {14, "Ensemble"}}, 4},
				{"DigiPro", {{6, "Wave"}, {7, "Beat box"}, {32, "Double draw"}, {33, "Ensemble"}}, 4},
				{"FM+", {{8, "Static"}, {9, "Parallel"}, {10, "Dynamic"}}, 4},
				{"Voice", {{11, "VO-6"}}, 4},
				{"Effects", {{12, "Thru"}, {13, "Reverb"}, {15, "Chorus"}, {16, "Dynamix"}, {17, "Ring mod"},
					{18, "Phaser"}, {19, "Flanger"}}, 4}};
			return groups;
		}

		constexpr float g_machineLine = SequencerModel::g_patternCellHeight + SequencerModel::g_patternGap;
	}

	std::vector<SequencerModel::MachineCell> SequencerModel::machineLayout(Rect& _rect,
		std::vector<MachineHeading>* _headings) const
	{
		// Laid out from (0, 0), then moved to the menu's place.
		std::vector<MachineCell> out;
		std::vector<MachineHeading> headings;
		const auto add = [&](const int _id, const std::string& _label, const Rect& _r)
		{
			const auto* info = findMachine(m_model, static_cast<uint16_t>(_id));
			if(!info)
				return;
			const std::string name = info->name;
			const auto dash = name.find('-');
			MachineCell c;
			c.id = _id;
			c.family = dash == std::string::npos ? name : name.substr(0, dash);
			c.name = dash == std::string::npos ? std::string() : name.substr(dash + 1);
			c.label = _label;
			c.rect = _r;
			out.push_back(c);
		};
		constexpr float gap = g_patternGap;
		constexpr float cellHeight = g_patternCellHeight;

		// Groups: a name, then its machines, so many to a row, in cells that share the width.
		const auto groups = [&](const std::vector<MachineGroup>& _groups, const float _x, const float _y,
			const float _label, const float _width)
		{
			auto y = _y;
			for(const auto& g : _groups)
			{
				headings.push_back({g.name, {}, {_x, y, _label, cellHeight}, false});
				const auto cellWidth = (_width - _label - gap * static_cast<float>(g.perRow - 1))
					/ static_cast<float>(g.perRow);
				for(size_t i = 0; i < g.machines.size(); ++i)
				{
					const auto col = static_cast<int>(i) % g.perRow;
					if(i > 0 && col == 0)
						y += g_machineLine;
					add(g.machines[i].id, g.machines[i].label,
						{_x + _label + static_cast<float>(col) * (cellWidth + gap), y, cellWidth, cellHeight});
				}
				y += g_machineLine;
			}
			return y - gap;
		};

		const auto top = g_menuPad + g_menuTitle;
		float width = 0;
		float height = 0;
		if(m_model == md::MachineModel::Machinedrum)
		{
			// The drums: a row for each instrument, a column for each family, a slot's machines sharing it two to
			// a line; a single one takes the slot's width.
			constexpr float label = 76.0f;
			constexpr float cell = 56.0f;
			constexpr float column = 2 * cell + gap;
			constexpr float columnGap = 10.0f;
			constexpr float header = 18.0f;
			const auto& drums = drumMachines();
			constexpr int rows = static_cast<int>(std::size(g_drumRows));
			constexpr int columns = static_cast<int>(std::size(g_drumColumns));
			const auto x0 = g_menuPad;
			for(int c = 0; c < columns; ++c)
			{
				headings.push_back({g_drumColumns[c].first, g_drumColumns[c].second,
					{x0 + label + static_cast<float>(c) * (column + columnGap), top, column, header}, true});
			}
			auto y = top + header;
			for(int r = 0; r < rows; ++r)
			{
				int lines = 1;
				for(int c = 0; c < columns; ++c)
				{
					std::vector<const DrumMachine*> slot;
					for(const auto& d : drums)
						if(d.row == r && d.column == c)
							slot.push_back(&d);
					lines = std::max(lines, (static_cast<int>(slot.size()) + 1) / 2);
					const auto cx = x0 + label + static_cast<float>(c) * (column + columnGap);
					for(size_t i = 0; i < slot.size(); ++i)
					{
						const auto single = slot.size() == 1;
						add(slot[i]->id, slot[i]->label, {cx + (single ? 0.0f : static_cast<float>(i % 2) * (cell + gap)),
							y + static_cast<float>(i / 2) * g_machineLine, single ? column : cell, cellHeight});
					}
				}
				headings.push_back({g_drumRows[r], {}, {x0, y, label, cellHeight}, false});
				y += static_cast<float>(lines) * g_machineLine;
			}
			const auto drumsWidth = label + static_cast<float>(columns) * column + static_cast<float>(columns - 1)
				* columnGap;
			const auto drumsBottom = y - gap;

			// The rest beside the drums, or under them on a narrow board.
			constexpr float otherWidth = 470.0f;
			constexpr float blockGap = 24.0f;
			const auto beside = 2 * g_menuPad + drumsWidth + blockGap + otherWidth <= m_width - 16.0f;
			const auto ox = beside ? x0 + drumsWidth + blockGap : x0;
			const auto oy = beside ? top + header : drumsBottom + 14.0f;
			const auto otherBottom = groups(mdOtherMachines(), ox, oy, 60.0f, beside ? otherWidth : drumsWidth);
			width = 2 * g_menuPad + (beside ? drumsWidth + blockGap + otherWidth : drumsWidth);
			height = std::max(drumsBottom, otherBottom) + g_menuPad;
		}
		else
		{
			constexpr float w = 80.0f + 4 * 92.0f - g_patternGap;
			width = 2 * g_menuPad + w;
			height = groups(mmMachines(), g_menuPad, top, 80.0f, w) + g_menuPad;
		}

		// Under the track's row, kept on the board.
		const auto t = std::max(m_machinesTrack, 0);
		auto menuTop = rowTop(t) + m_rowHeight;
		if(menuTop + height > m_height - 8.0f)
			menuTop = std::max(g_topBar + 2.0f, rowTop(t) - height);
		if(menuTop + height > m_height - 8.0f)
			menuTop = std::max(g_topBar + 2.0f, m_height - 8.0f - height);
		_rect = {8.0f, menuTop, width, height};
		for(auto& c : out)
		{
			c.rect.x += _rect.x;
			c.rect.y += _rect.y;
		}
		for(auto& h : headings)
		{
			h.rect.x += _rect.x;
			h.rect.y += _rect.y;
		}
		if(_headings)
			*_headings = std::move(headings);
		return out;
	}

	SequencerModel::Rect SequencerModel::machinesRect() const
	{
		Rect r;
		(void)machineLayout(r);
		return r;
	}

	std::vector<SequencerModel::MachineCell> SequencerModel::machineCells() const
	{
		Rect r;
		return machineLayout(r);
	}

	std::vector<SequencerModel::MachineHeading> SequencerModel::machineHeadings() const
	{
		Rect r;
		std::vector<MachineHeading> headings;
		(void)machineLayout(r, &headings);
		return headings;
	}

	SequencerModel::Hit SequencerModel::machinesHit(const float _x, const float _y) const
	{
		Hit hit;
		Rect r;
		const auto cells = machineLayout(r);
		if(!r.contains(_x, _y))
		{
			hit.kind = HitKind::MenuOutside;
			return hit;
		}
		hit.kind = HitKind::MenuInside;
		hit.track = m_machinesTrack;
		for(const auto& c : cells)
		{
			if(!c.rect.contains(_x, _y))
				continue;
			hit.kind = HitKind::MachineCell;
			hit.param = c.id;
			break;
		}
		return hit;
	}

	SequencerModel::Rect SequencerModel::patternsRect() const
	{
		const auto groups = static_cast<float>(g_patternColumns / 4 - 1);
		const auto width = 2 * g_menuPad + g_patternCellWidth * g_patternColumns + g_patternGap * (g_patternColumns - 1)
			+ g_patternGroupGap * groups;
		const auto rows = static_cast<float>(g_patterns / g_patternColumns);
		const auto height = 2 * g_menuPad + g_menuTitle + g_patternCellHeight * rows + g_patternGap * (rows - 1);
		const auto left = std::max(8.0f, std::min(launchButton().x - g_menuPad, m_width - width - 8.0f));
		return {left, g_topBar + 2.0f, width, height};
	}

	SequencerModel::Rect SequencerModel::patternCell(const int _pattern) const
	{
		if(_pattern < 0 || _pattern >= g_patterns)
			return {};
		const auto r = patternsRect();
		const auto column = _pattern % g_patternColumns;
		const auto row = static_cast<float>(_pattern / g_patternColumns);
		const auto x = r.x + g_menuPad + static_cast<float>(column) * (g_patternCellWidth + g_patternGap)
			+ static_cast<float>(column / 4) * g_patternGroupGap;
		const auto y = r.y + g_menuPad + g_menuTitle + row * (g_patternCellHeight + g_patternGap);
		return {x, y, g_patternCellWidth, g_patternCellHeight};
	}

	SequencerModel::Hit SequencerModel::patternsBarHit(const float _x, const float _y) const
	{
		Hit hit;
		if(launchButton().contains(_x, _y) && shownPattern() >= 0)
		{
			hit.kind = HitKind::Launch;
			hit.pattern = shownPattern();
		}
		else if(patternButton().contains(_x, _y))
			hit.kind = HitKind::Patterns;
		else if(lengthBox().contains(_x, _y) && hasView())
			hit.kind = HitKind::Length;
		else if(followButton().contains(_x, _y))
		{
			hit.kind = HitKind::Follow;
			hit.pattern = m_machinePattern;
		}
		else if(!hasView())
			return hit;
		else if(speedBox().contains(_x, _y))
			hit.kind = HitKind::Speed;
		else if(swingBox().contains(_x, _y))
			hit.kind = HitKind::Swing;
		else if(accentBox().contains(_x, _y))
			hit.kind = HitKind::Accent;
		else if(tempoBox().contains(_x, _y))
			hit.kind = HitKind::Tempo;
		return hit;
	}

	SequencerModel::Hit SequencerModel::patternsHit(const float _x, const float _y) const
	{
		Hit hit;
		if(!patternsRect().contains(_x, _y))
		{
			hit.kind = HitKind::MenuOutside;
			return hit;
		}
		hit.kind = HitKind::MenuInside;
		for(int p = 0; p < g_patterns; ++p)
		{
			const auto cell = patternCell(p);
			if(!cell.contains(_x, _y))
				continue;
			hit.kind = _x < cell.x + g_patternLaunch ? HitKind::PatternLaunch : HitKind::PatternCell;
			hit.pattern = p;
			break;
		}
		return hit;
	}

	// Edits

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

	md::RamEdit SequencerModel::noteEdit(const int _track, const int _step, const int _note) const
	{
		if(hasNotes() && trig(_track, _step))
		{
			// Only the note, as holding the trig and pressing Right does: a trig that starts some of its envelopes,
			// or none, keeps to them.
			md::RamEdit edit;
			edit.kind = md::RamEdit::Kind::Note;
			edit.pattern = static_cast<uint8_t>(std::max(0, m_view.pattern));
			edit.track = static_cast<uint8_t>(_track);
			edit.step = static_cast<uint8_t>(_step);
			edit.value = static_cast<uint8_t>(std::clamp(_note, 0, 127));
			return edit;
		}
		auto edit = trigEdit(_track, _step, true);
		edit.note = static_cast<uint8_t>(std::clamp(_note, 0, 127));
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

	md::RamEdit SequencerModel::lengthEdit(const int _length) const
	{
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::Length;
		edit.pattern = static_cast<uint8_t>(std::max(m_view.pattern, 0));
		edit.value = static_cast<uint8_t>(std::clamp(_length, md::RamBridge::g_minLength, m_layout.steps));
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
