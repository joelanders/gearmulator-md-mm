#include "mdSequencerModel.h"

#include "mdMachineTable.h"

#include <algorithm>
#include <cmath>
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
		if(m_mutesPending && m_view.mutes == wantedMutes())
			m_mutesPending = false;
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
		m_mutesPending = wantedMutes() != m_view.mutes;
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
		m_mutesPending = wantedMutes() != m_view.mutes;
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

	std::vector<int> SequencerModel::linked() const
	{
		auto out = m_pickedTracks;
		for(const auto& t : m_picked)
			out.push_back(t.track);
		tidy(out);
		return out;
	}

	bool SequencerModel::isLinked(const int _track) const
	{
		return contains(m_pickedTracks, _track)
			|| std::any_of(m_picked.begin(), m_picked.end(), [&](const Trig& _t) { return _t.track == _track; });
	}

	std::vector<int> SequencerModel::targets(const int _track) const
	{
		auto l = linked();
		return contains(l, _track) ? l : std::vector<int>{_track};
	}

	std::vector<int> SequencerModel::linkRows(const int _track, const int _param) const
	{
		const auto name = label(_track, _param);
		std::vector<int> out;
		for(const auto t : targets(_track))
			if(label(t, _param) == name)
				out.push_back(t);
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
		m_pickedTracks.clear();
		m_anchor.reset();
	}

	void SequencerModel::clickName(const int _track, const bool _add)
	{
		if(_track < 0 || _track >= m_tracks)
			return;
		const auto l = linked();
		if(_add)
		{
			if(contains(l, _track))
			{
				m_pickedTracks.erase(std::remove(m_pickedTracks.begin(), m_pickedTracks.end(), _track),
					m_pickedTracks.end());
				m_picked.erase(std::remove_if(m_picked.begin(), m_picked.end(),
					[&](const Trig& _t) { return _t.track == _track; }), m_picked.end());
				if(m_anchor && m_anchor->track == _track)
					m_anchor.reset();
			}
			else
			{
				m_pickedTracks.push_back(_track);
				tidy(m_pickedTracks);
			}
		}
		else if(l.size() == 1 && l.front() == _track)
			clearSelection();
		else
		{
			clearSelection();
			m_pickedTracks = {_track};
		}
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
			m_pickedTracks.clear();
		}
		else
		{
			m_picked = {t};
			m_pickedTracks.clear();
			m_anchor = t;
		}
	}

	void SequencerModel::endSweep()
	{
		m_band.reset();
		if(!m_picked.empty())
			m_cursor = m_picked.front();
	}

	void SequencerModel::sweep(const Band& _band, const std::vector<Trig>& _base, const bool _keepTracks)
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
		if(!_keepTracks)
			m_pickedTracks.clear();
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
		tidy(_view.pages);
		m_trackViews[static_cast<size_t>(_track)] = std::move(_view);
		tracksChanged();
	}

	SequencerModel::TrackView SequencerModel::defaults(const int _track) const
	{
		TrackView v;
		v.open = true;
		v.lanes = shown(_track, lockedParams(_track));
		if(!slots(_track, 0).empty())
			v.pages.push_back(0);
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
			tracks = targets(_track);
		for(const auto t : tracks)
		{
			auto& v = m_trackViews[static_cast<size_t>(t)];
			if(open && v.lanes.empty() && v.pages.empty())
				v = defaults(t);
			v.open = open;
		}
		tracksChanged();
	}

	std::string SequencerModel::saveTracks() const
	{
		// A line per track that shows anything: "track open lanes pages", lists as "0,17" or "-".
		std::string out;
		for(int t = 0; t < m_tracks; ++t)
		{
			const auto& v = m_trackViews[static_cast<size_t>(t)];
			if(!v.open && v.lanes.empty() && v.pages.empty())
				continue;
			out += std::to_string(t) + ' ' + (v.open ? '1' : '0') + ' ' + printList(v.lanes) + ' ' + printList(v.pages)
				+ '\n';
		}
		// While tracks are soloed, the mutes set here are only here: "s solos mutes", as track masks.
		if(m_solos)
			out += "s " + std::to_string(m_solos) + ' ' + std::to_string(m_userMutes) + '\n';
		return out;
	}

	void SequencerModel::loadTracks(const std::string& _text)
	{
		m_trackViews = {};
		m_solos = 0;
		std::stringstream lines(_text);
		std::string line;
		while(std::getline(lines, line))
		{
			std::stringstream ss(line);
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
			int t = -1, open = 0;
			std::string lanes, pages = "-";
			if(!(ss >> t >> open >> lanes) || t < 0 || t >= m_tracks)
				continue;
			ss >> pages;
			auto& v = m_trackViews[static_cast<size_t>(t)];
			v.open = open != 0;
			v.lanes = parseList(lanes);
			for(const auto g : parseList(pages))
				if(static_cast<size_t>(g) < groups().size())
					v.pages.push_back(g);
		}
		m_menu.reset();
		m_mutesPending = hasView() && wantedMutes() != m_view.mutes;
		tracksChanged();
	}

	void SequencerModel::tracksChanged()
	{
		++m_tracksRevision;
		relayout();
	}

	// The menu

	void SequencerModel::openMenu(const int _track, const float _bottom, const bool _right)
	{
		if(_track < -1 || _track >= m_tracks)
			return;
		m_menu = Menu{_track, _bottom, _right};
		m_patternsOpen = false;
	}

	std::vector<int> SequencerModel::menuTracks() const
	{
		if(!m_menu)
			return {};
		if(m_menu->track >= 0)
			return targets(m_menu->track);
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
		if(ts.size() == 1)
			return trackName(ts.front()) + ", track " + std::to_string(ts.front() + 1);
		std::string out = "Tracks ";
		for(size_t i = 0; i < ts.size(); ++i)
			out += (i == 0 ? "" : i + 1 == ts.size() ? " and " : ", ") + std::to_string(ts[i] + 1);
		return out;
	}

	std::vector<SequencerModel::MenuColumn> SequencerModel::menuLayout(Rect& _rect) const
	{
		_rect = {};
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
		float height = 2 * g_menuPad + g_menuTitle + g_menuGap * static_cast<float>(rows - 1);
		for(const auto h : rowHeights)
			height += h;
		const auto width = 2 * g_menuPad + g_menuColumn * static_cast<float>(perRow) + g_menuGap * static_cast<float>(perRow - 1);
		const auto left = m_menu->right ? std::max(8.0f, choiceX() - width) : g_gutter + 4.0f;
		const auto top = std::max(50.0f, std::min(m_height - height - 10.0f, m_menu->bottom + 2.0f));
		_rect = {left, top, width, height};

		auto y = top + g_menuPad + g_menuTitle;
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

	bool SequencerModel::menuShows(const int _param) const
	{
		auto any = false;
		for(const auto t : menuTracks())
		{
			if(label(t, _param).empty())
				continue;
			if(!contains(trackView(t).lanes, static_cast<uint8_t>(_param)))
				return false;
			any = true;
		}
		return any;
	}

	bool SequencerModel::menuLit(const int _track) const
	{
		return m_menu && contains(menuTracks(), _track);
	}

	void SequencerModel::chooseParam(const int _param)
	{
		// On each of the menu's tracks whose machine has the parameter.
		choose(&TrackView::lanes, _param, !menuShows(_param), [this, _param](const int _t)
		{
			return !label(_t, _param).empty();
		});
	}

	bool SequencerModel::showsPage(const int _track, const int _group) const
	{
		if(_track < 0)
		{
			auto any = false;
			for(int t = 0; t < m_tracks; ++t)
			{
				if(slots(t, _group).empty())
					continue;
				if(!showsPage(t, _group))
					return false;
				any = true;
			}
			return any;
		}
		const auto& v = trackView(_track);
		return v.open && contains(v.pages, static_cast<uint8_t>(_group));
	}

	bool SequencerModel::showsPageSomewhere(const int _group) const
	{
		for(int t = 0; t < m_tracks; ++t)
			if(showsPage(t, _group))
				return true;
		return false;
	}

	void SequencerModel::togglePage(const int _track, const int _group)
	{
		if(_track < -1 || _track >= m_tracks || _group < 0 || _group >= static_cast<int>(groups().size()))
			return;
		// On the track and each selected with it (or every track) whose machine has sliders in the group. The page
		// shown on a closed track opens it with that page alone, as the toggles showed none; the last thing hidden
		// closes it.
		const auto add = !showsPage(_track, _group);
		const auto u = static_cast<uint8_t>(_group);
		std::vector<int> tracks;
		if(_track < 0)
			for(int t = 0; t < m_tracks; ++t)
				tracks.push_back(t);
		else
			tracks = targets(_track);
		for(const auto t : tracks)
		{
			if(slots(t, _group).empty())
				continue;
			auto& v = m_trackViews[static_cast<size_t>(t)];
			if(add && !v.open)
				v.pages.clear();
			if(add)
				v.pages.push_back(u);
			else
				v.pages.erase(std::remove(v.pages.begin(), v.pages.end(), u), v.pages.end());
			tidy(v.pages);
			v.open = !v.lanes.empty() || !v.pages.empty();
		}
		tracksChanged();
	}

	std::string SequencerModel::pageLetter(const std::string& _groupName)
	{
		if(_groupName.empty())
			return {};
		const auto last = _groupName.back();
		return std::string(1, last >= '0' && last <= '9' ? last : _groupName.front());
	}

	void SequencerModel::choose(std::vector<uint8_t> TrackView::*_list, const int _item, const bool _add,
		const std::function<bool(int)>& _has)
	{
		if(!m_menu)
			return;
		const auto u = static_cast<uint8_t>(_item);
		for(const auto t : menuTracks())
		{
			if(!_has(t))
				continue;
			auto& v = m_trackViews[static_cast<size_t>(t)];
			auto& list = v.*_list;
			if(_add)
				list.push_back(u);
			else
				list.erase(std::remove(list.begin(), list.end(), u), list.end());
			tidy(list);
			v.open = !v.lanes.empty() || !v.pages.empty();
		}
		tracksChanged();
	}

	// Pointer and values

	bool SequencerModel::lit(const int _track, const int _param) const
	{
		const auto& h = m_hover;
		if(h.param != _param)
			return false;
		switch(h.kind)
		{
		case HitKind::Slider:
			return contains(linkRows(h.track, h.param), _track);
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
		for(const auto t : linkRows(_track, _param))
		{
			PlanRow row;
			row.track = t;
			row.steps = pickedSteps(t);
			if(row.steps.empty())
			{
				row.kit = base(t, _param);
				if(row.kit < 0)
					continue;
			}
			for(const auto s : row.steps)
			{
				const auto v = value(t, s, _param);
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
				out.push_back({t.track, {}, {}, -1});
			const auto v = value(t.track, t.step, _param);
			out.back().steps.push_back(t.step);
			out.back().start.push_back(v < 0 ? 64 : v);
		}
		return out;
	}

	std::vector<SequencerModel::Trig> SequencerModel::sliderUnlocks(const int _track, const int _param) const
	{
		std::vector<Trig> out;
		for(const auto t : linkRows(_track, _param))
			for(const auto s : pickedSteps(t))
				if(lock(t, s, _param))
					out.push_back({t, s});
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
				+ m_notesHeight[static_cast<size_t>(_t)], pagesHeight(_t));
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
		return rowTop(_track) + m_rowHeight * static_cast<float>(1 + _lane) + notesHeight(_track);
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

	int SequencerModel::pageColumns() const
	{
		return (static_cast<int>(groups().size()) + 1) / 2;
	}

	float SequencerModel::pageGridWidth() const
	{
		return static_cast<float>(pageColumns()) * (g_pageToggle + 1.0f) - 1.0f;
	}

	float SequencerModel::columnWidth() const
	{
		// The toggles, then a page's panel, then room for the scroll bar.
		return 6.0f + pageGridWidth() + 6.0f + g_slidersPerRow * (g_sliderWidth + g_sliderGap) - g_sliderGap + 6.0f + 9.0f;
	}

	SequencerModel::Rect SequencerModel::pageToggleRect(const int _track, const int _group) const
	{
		// At the column's left, two rows by the track's row, the groups in order across: on the MD Synth and Effects
		// over Routing. Track -1's are in the ruler's row.
		if(_group < 0 || _group >= static_cast<int>(groups().size()) || _track < -1 || _track >= m_tracks)
			return {};
		const auto rowTopY = _track < 0 ? g_topBar : rowTop(_track);
		const auto row = _track < 0 ? g_ruler : m_rowHeight;
		const auto size = std::min(g_pageToggle, (row - 3.0f) / 2);
		const auto c = static_cast<float>(_group % pageColumns());
		const auto k = static_cast<float>(_group / pageColumns());
		const auto top = rowTopY + (row - 2 * size - 1.0f) / 2;
		return {timelineWidth() + 6.0f + c * (g_pageToggle + 1.0f), top + k * (size + 1.0f), g_pageToggle, size};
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
		// From the track's top: each page a panel, the pages stacked. A slider sits where its knob is on the machine,
		// A to D across the top and E to H below, so a machine without some knobs leaves gaps.
		std::vector<Page> out;
		const auto& v = trackView(_track);
		if(!v.open)
			return out;
		auto y = 2.0f;
		for(const auto g : v.pages)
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
			page.panel = {timelineWidth() + 6.0f + pageGridWidth() + 6.0f, y, g_slidersPerRow * (g_sliderWidth + g_sliderGap) - g_sliderGap + 6.0f,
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
		// Room for the lock count between it and Panel.
		const auto panel = panelButton();
		return {panel.x - 16.0f - 92.0f - 12.0f - 28.0f, panel.y, 28.0f, panel.h};
	}

	SequencerModel::Rect SequencerModel::undoButton() const
	{
		auto r = redoButton();
		r.x -= r.w + 4.0f;
		return r;
	}

	SequencerModel::Hit SequencerModel::hitTest(const float _x, const float _y) const
	{
		Hit hit;
		if(m_menu)
		{
			Rect r;
			const auto columns = menuLayout(r);
			if(!r.contains(_x, _y))
			{
				hit.kind = HitKind::MenuOutside;
				return hit;
			}
			hit.kind = HitKind::MenuInside;
			hit.track = m_menu->track;
			// A column's heading only names it.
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
			else
				hit = patternsBarHit(_x, _y);
			return hit;
		}
		if(_y >= m_height || !hasView())
			return hit;

		// The ruler's row, for every track: the arrow opens or closes them all, the sliders icon chooses lanes for
		// all, and the page toggles show pages on all.
		if(_y < rowsTop())
		{
			if(_x < 28.0f)
				hit.kind = HitKind::Fold;
			else if(_x >= soloRect(0).right() + 1.0f && _x < timelineWidth())
			{
				hit.kind = HitKind::Choice;
				hit.bottom = rowsTop();
			}
			for(int g = 0; g < static_cast<int>(groups().size()) && hit.kind == HitKind::None; ++g)
			{
				if(!pageToggleRect(-1, g).contains(_x, _y))
					continue;
				for(int t = 0; t < m_tracks && hit.kind == HitKind::None; ++t)
				{
					if(slots(t, g).empty())
						continue;
					hit.kind = HitKind::Page;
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
				for(int g = 0; g < static_cast<int>(groups().size()); ++g)
				{
					if(!pageToggleRect(t, g).contains(_x, _y) || slots(t, g).empty())
						continue;
					hit.kind = HitKind::Page;
					hit.track = t;
					hit.group = g;
					return hit;
				}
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
				if(_x < 28.0f)
					hit.kind = HitKind::Fold;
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
		s.trig = trig(_track, _step);
		if(s.trig && hasNotes())
			s.note = note(_track, _step);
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
		if(!hasView() || _edit.pattern != m_view.pattern
			|| (_edit.kind != Kind::Trig && _edit.kind != Kind::Lock && _edit.kind != Kind::Unlock))
			return;
		if(!m_change)
			m_change = Change{m_view.pattern, {}, {}};
		const int track = _edit.track;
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
				after = {};
			else
			{
				after.trig = true;
				if(hasNotes())
					after.note = _edit.note;
			}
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
		default:
			break;
		}
	}

	void SequencerModel::recordKit(const int _track, const int _param, const int _value)
	{
		if(!hasView())
			return;
		if(!m_change)
			m_change = Change{m_view.pattern, {}, {}};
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
		m_undo.push_back(std::move(change));
		if(m_undo.size() > g_undoDepth)
			m_undo.erase(m_undo.begin());
		m_redo.clear();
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
		for(const auto& c : _change.steps)
		{
			const auto& from = _undo ? c.after : c.before;
			const auto& to = _undo ? c.before : c.after;
			md::RamEdit edit;
			edit.pattern = static_cast<uint8_t>(_change.pattern);
			edit.track = static_cast<uint8_t>(c.track);
			edit.step = static_cast<uint8_t>(c.step);
			if(!to.trig)
			{
				if(from.trig)
				{
					edit.kind = md::RamEdit::Kind::Trig;
					edit.on = false;
					out.edits.push_back(edit);
				}
				continue;
			}
			if(!from.trig || from.note != to.note)
			{
				edit.kind = md::RamEdit::Kind::Trig;
				edit.on = true;
				edit.note = static_cast<uint8_t>(to.note >= 0 ? to.note : g_defaultNote);
				out.edits.push_back(edit);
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
				if(from.trig && value(from, l.first) == l.second)
					continue;
				edit.kind = md::RamEdit::Kind::Lock;
				edit.param = l.first;
				edit.value = l.second;
				out.edits.push_back(edit);
			}
			if(!from.trig)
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
			// Locks on knobs the track's machine does not have stay behind.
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
		for(const auto& p : m_picked)
			m_clipboard.push_back({p.track - t0, p.step - s0, stepState(p.track, p.step)});
		return true;
	}

	std::optional<std::vector<md::RamEdit>> SequencerModel::pasteEdits()
	{
		if(m_clipboard.empty() || !m_cursor || !hasView())
			return std::vector<md::RamEdit>{};
		std::vector<Placed> place;
		std::vector<Trig> landed;
		auto width = 0;
		for(const auto& c : m_clipboard)
		{
			const Placed p{m_cursor->track + c.track, m_cursor->step + c.step, c.state};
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
		const auto next = m_cursor->step + (width + 3) / 4 * 4;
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
			place.push_back({p.track + _tracks, p.step + _steps, stepState(p.track, p.step)});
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
		m_patternsOpen = true;
		m_menu.reset();
	}

	SequencerModel::Rect SequencerModel::followButton() const
	{
		if(m_follow || m_machinePattern < 0)
			return {};
		return {324.0f, 10.0f, 52.0f, 24.0f};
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
