// Firmware test for md::RamBridge, run for each machine whose ROM is supplied (GEARMULATOR_MD_FIRMWARE_BIN,
// GEARMULATOR_MM_FIRMWARE_BIN). Edits go through the bridge's queue and land in Device::processAudio, as they would
// in the plugin. Checks:
// - locks made on the emulated front panel, then made again through the bridge in another order, leave identical
//   pattern bytes;
// - deleting a trig that holds locks, from the panel and through the bridge, leaves identical pattern bytes;
// - while playing, a trig added two steps ahead is heard and a step locked to volume 0 is silent;
// - edits submitted from another thread while the machine runs match a plain model of the same rules;
// - SET STATUS chooses the pattern played, stopped, in the scale setup and in record mode, and while playing at the
//   playing pattern's end;
// - edits to a pattern that is not playing leave the playing one and its sequence alone, and are heard once chosen;
// - a length set through the bridge leaves the bytes the panel's scale setup leaves, MD pages included, and the
//   sequencer keeps to a length changed while it plays.
// - accent, slide and swing (MD: the pattern-wide masks, their ALL switches and each track's own), the amounts, the
//   MD's scale setup and the MM's off trigs, single trig types and notes, made on the panel and through the bridge,
//   leave identical pattern bytes;
// - an accented step plays louder, a swung step plays late, and an MM off trig ends a held note;
// - tempo, machine and kit by SysEx: the tempo and kit take at once, an assigned machine plays, while a machine id
//   written into the working kit does not change the sound;
// - the kit saved through the bridge leaves the bytes SAVE KIT leaves, and while kits change under playing patterns
//   and a sound is being changed, no kit is saved over another.
#include "mdLib/mdautomation.h"
#include "mdLib/mddevice.h"
#include "mdLib/mdmidiprotocol.h"
#include "mdLib/mdpanel.h"
#include "mdLib/mdromloader.h"
#include "baseLib/filesystem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
	using md::PanelControl;
	using md::PanelEncoder;

	void require(const bool _condition, const std::string& _message)
	{
		if(!_condition)
			throw std::runtime_error(_message);
	}

	class Machine
	{
	public:
		Machine(const md::MachineModel _model, const char* _romPath) : m_model(_model)
		{
			std::vector<uint8_t> rom;
			require(baseLib::filesystem::readFile(rom, _romPath), "could not read the ROM");
			require(md::RomLoader::isRomForModel(rom, _model), "ROM fingerprint mismatch");
			synthLib::DeviceCreateParams params;
			params.romData = std::move(rom);
			params.romName = _romPath;
			params.customData = md::deviceCustomData(_model);
			// No homePath: no user storage is loaded or written.
			m_device = std::make_unique<md::Device>(params);
			for(size_t i = 0; i < m_out.size(); ++i)
			{
				m_out[i].resize(256);
				m_outputs[i] = m_out[i].data();
			}
			m_silence.resize(256, 0.0f);
			for(auto& input : m_inputs)
				input = m_silence.data();
		}

		md::MachineModel model() const { return m_model; }
		md::Hardware& hardware() { return m_device->getHardware(); }
		md::RamBridge& bridge() { return *m_device->getRamBridge(); }
		md::MicrocontrollerRamBridgeMemory memory() { return md::MicrocontrollerRamBridgeMemory(hardware().getUC()); }

		void render(const uint32_t _frames)
		{
			for(uint32_t done = 0; done < _frames;)
			{
				const auto n = std::min<uint32_t>(256, _frames - done);
				m_device->process(m_inputs, m_outputs, n, m_midiIn, m_midiOut);
				if(m_recording)
					m_audio.insert(m_audio.end(), m_out[0].begin(), m_out[0].begin() + n);
				done += n;
			}
		}

		void seconds(const double _seconds) { render(static_cast<uint32_t>(_seconds * md::g_samplerate)); }

		void boot()
		{
			for(uint32_t waited = 0; !hardware().isFirmwareMidiReady(); waited += 256)
			{
				require(waited < 40 * md::g_samplerate, "firmware did not become ready");
				render(256);
			}
			// The panel ignores keys while the boot screens show.
			seconds(m_model == md::MachineModel::Monomachine ? 12.0 : 15.0);
		}

		void press(const PanelControl _control)
		{
			const auto p = packet(_control);
			const uint8_t keep = m_held && m_held->row == p.row ? m_held->mask : 0;
			require(hardware().trySendPanelEvent(p.row, static_cast<uint8_t>(p.mask | keep)), "panel press rejected");
			seconds(0.05);
			require(hardware().trySendPanelEvent(p.row, keep), "panel release rejected");
			seconds(0.05);
		}

		void hold(const PanelControl _control)
		{
			m_held = packet(_control);
			require(hardware().trySendPanelEvent(m_held->row, m_held->mask), "panel hold rejected");
			seconds(0.05);
		}

		void release()
		{
			require(m_held.has_value(), "nothing held");
			require(hardware().trySendPanelEvent(m_held->row, 0), "panel release rejected");
			m_held.reset();
			seconds(0.05);
		}

		void turn(const PanelEncoder _encoder, const int _steps)
		{
			const auto command = md::panelEncoderCommand(m_model, _encoder);
			require(command.has_value(), "missing encoder mapping");
			for(int i = 0; i < std::abs(_steps); ++i)
			{
				require(hardware().trySendPanelEvent(*command, _steps > 0 ? uint8_t{1} : uint8_t{0xff}), "encoder rejected");
				seconds(0.03);
			}
		}

		// A SysEx message into the machine's MIDI input, as the plugin's editor sends one.
		void sysex(const std::vector<uint8_t>& _message)
		{
			synthLib::SMidiEvent ev(synthLib::MidiEventSource::Editor);
			ev.sysex.assign(_message.begin(), _message.end());
			m_midiIn.push_back(ev);
			render(256);
			m_midiIn.clear();
		}

		void submit(const md::RamEdit& _edit)
		{
			while(!bridge().submit(_edit))
				render(256);
		}

		// Runs until the published step equals _step, and returns the frame count at that point.
		size_t untilStep(const int _step)
		{
			for(uint32_t waited = 0; bridge().latestPlay().step != _step; waited += 256)
			{
				require(waited < 10 * md::g_samplerate, "sequencer did not reach step " + std::to_string(_step + 1));
				render(256);
			}
			return m_audio.size();
		}

		void startRecording() { m_audio.clear(); m_recording = true; }
		void stopRecording() { m_recording = false; }

		float peak(const size_t _from, const size_t _count) const
		{
			float p = 0.0f;
			for(size_t i = _from; i < std::min(m_audio.size(), _from + _count); ++i)
				p = std::max(p, std::fabs(m_audio[i]));
			return p;
		}

		const std::vector<float>& audio() const { return m_audio; }

	private:
		md::PanelPacket packet(const PanelControl _control) const
		{
			const auto p = md::panelPacket(m_model, _control);
			require(p.has_value(), "missing panel mapping");
			return *p;
		}

		const md::MachineModel m_model;
		std::unique_ptr<md::Device> m_device;
		std::array<std::vector<float>, 12> m_out;
		synthLib::TAudioOutputs m_outputs{};
		synthLib::TAudioInputs m_inputs{};
		std::vector<float> m_silence;
		std::vector<synthLib::SMidiEvent> m_midiIn, m_midiOut;
		std::optional<md::PanelPacket> m_held;
		std::vector<float> m_audio;
		bool m_recording = false;
	};

	struct Script
	{
		int rows;							// lock rows the panel script makes
		void (*locks)(Machine&);			// panel script making locks on pattern 0
		void (*deleteTrig)(Machine&);		// panel script deleting a trig that holds two of them
		int deleteTrack, deleteStep;		// that trig, 0-based
		int volumeParam;					// track volume as a lock parameter
		uint8_t note;						// MM: the note for an added trig
	};

	void mdLocks(Machine& _m)
	{
		_m.press(PanelControl::Record);
		_m.turn(PanelEncoder::SoundSelection, 8);	// track 9
		_m.hold(PanelControl::Trigger1); _m.turn(PanelEncoder::DataEntryC, 5); _m.release();
		_m.turn(PanelEncoder::SoundSelection, -4);	// track 5
		_m.hold(PanelControl::Trigger9); _m.turn(PanelEncoder::DataEntryA, -7); _m.release();
		_m.turn(PanelEncoder::SoundSelection, 4);	// track 9
		_m.hold(PanelControl::Trigger3); _m.turn(PanelEncoder::DataEntryA, 3); _m.release();
		_m.hold(PanelControl::Trigger1); _m.turn(PanelEncoder::DataEntryA, 2); _m.release();
		_m.turn(PanelEncoder::SoundSelection, -8);	// track 1, effects page
		_m.press(PanelControl::SynthesisEffectsRouting);
		_m.hold(PanelControl::Trigger1); _m.turn(PanelEncoder::DataEntryB, -4); _m.release();
		_m.press(PanelControl::Record);
	}

	void mdDeleteTrig(Machine& _m)
	{
		_m.press(PanelControl::Record);
		_m.turn(PanelEncoder::SoundSelection, 8);	// track 9
		_m.press(PanelControl::Trigger1);
		_m.press(PanelControl::Record);
	}

	void mmLocks(Machine& _m)
	{
		_m.press(PanelControl::Record);
		_m.press(PanelControl::Track2);
		_m.hold(PanelControl::Trigger3); _m.turn(PanelEncoder::DataEntryA, 5); _m.release();
		_m.press(PanelControl::Track1);
		_m.hold(PanelControl::Trigger1); _m.turn(PanelEncoder::DataEntryB, -10); _m.release();
		_m.press(PanelControl::DataPageForward);	// amp page
		_m.press(PanelControl::Track2);
		_m.hold(PanelControl::Trigger5); _m.turn(PanelEncoder::DataEntryF, -30); _m.release();
		_m.press(PanelControl::Track1);
		_m.hold(PanelControl::Trigger1); _m.turn(PanelEncoder::DataEntryF, -20); _m.release();
		_m.press(PanelControl::Track2);
		_m.hold(PanelControl::Trigger5); _m.turn(PanelEncoder::DataEntryA, 4); _m.release();
		_m.hold(PanelControl::Trigger3); _m.turn(PanelEncoder::DataEntryF, -10); _m.release();
		_m.press(PanelControl::Record);
	}

	void mmDeleteTrig(Machine& _m)
	{
		_m.press(PanelControl::Record);
		_m.press(PanelControl::Track2);
		_m.press(PanelControl::Trigger5);
		_m.press(PanelControl::Record);
	}

	md::RamEdit edit(const md::RamEdit::Kind _kind, const int _track, const int _step)
	{
		md::RamEdit e;
		e.kind = _kind;
		e.pattern = 0;
		e.track = static_cast<uint8_t>(_track);
		e.step = static_cast<uint8_t>(_step);
		return e;
	}

	void testPanelEquivalence(Machine& _m, const Script& _script)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto original = bridge.readPatternBytes(mem, 0);
		_script.locks(_m);
		const auto panel = bridge.readPatternBytes(mem, 0);
		md::RamPatternView view;
		bridge.readPattern(mem, 0, view);
		require(view.rowCount == _script.rows, "panel made " + std::to_string(view.rowCount) + " lock rows");

		// The same locks through the bridge, last row and last step first.
		bridge.writePatternBytes(mem, 0, original);
		for(int r = view.rowCount - 1; r >= 0; --r)
			for(int s = 63; s >= 0; --s)
			{
				const auto& row = view.rows[static_cast<size_t>(r)];
				if(row.values[static_cast<size_t>(s)] == 0xff)
					continue;
				auto e = edit(md::RamEdit::Kind::Lock, row.track, s);
				e.param = row.param;
				e.value = row.values[static_cast<size_t>(s)];
				_m.submit(e);
			}
		_m.render(512);
		require(bridge.readPatternBytes(mem, 0) == panel, "bridge locks differ from panel locks");

		bridge.writePatternBytes(mem, 0, panel);
		_script.deleteTrig(_m);
		const auto panelDeleted = bridge.readPatternBytes(mem, 0);
		require(panelDeleted != panel, "panel trig deletion changed nothing");
		bridge.writePatternBytes(mem, 0, panel);
		auto e = edit(md::RamEdit::Kind::Trig, _script.deleteTrack, _script.deleteStep);
		e.on = false;
		_m.submit(e);
		_m.render(512);
		require(bridge.readPatternBytes(mem, 0) == panelDeleted, "bridge trig deletion differs from the panel's");
		bridge.writePatternBytes(mem, 0, original);
	}

	void testPlayback(Machine& _m, const Script& _script)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		// Pattern 0 cut down to track 1: its factory trigs on steps 1 and 17.
		md::RamPatternView view;
		bridge.readPattern(mem, 0, view);
		for(int t = 1; t < bridge.layout().tracks; ++t)
			for(int s = 0; s < 64; ++s)
				if(view.trigs[static_cast<size_t>(t)] >> s & 1)
					bridge.setTrig(mem, 0, t, s, false);
		require((view.trigs[0] & 0x10001) == 0x10001, "expected factory trigs on track 1 steps 1 and 17");

		bridge.watchPattern(md::RamBridge::g_watchPlaying);
		_m.press(PanelControl::Play);
		_m.startRecording();
		_m.untilStep(2);
		auto added = edit(md::RamEdit::Kind::Trig, 0, 4);
		added.note = _script.note;
		_m.submit(added);
		auto locked = edit(md::RamEdit::Kind::Lock, 0, 16);
		locked.param = static_cast<uint8_t>(_script.volumeParam);
		locked.value = 0;
		_m.submit(locked);
		const auto at5 = _m.untilStep(4);
		const auto at17 = _m.untilStep(16);
		_m.seconds(0.2);
		_m.stopRecording();
		_m.press(PanelControl::Stop);

		// The published step is seen at the next block, up to 256 frames after the sequencer ticks, and a hit starts
		// 2 ms (MD) to 22 ms (MM) after the tick. So the window opens 15 ms before the step was seen, and the
		// level before the step is taken from the 55 ms before that.
		const auto ms = [](const int _ms) { return static_cast<size_t>(_ms * md::g_samplerate / 1000); };
		const float before5 = _m.peak(at5 - ms(70), ms(55)), hit5 = _m.peak(at5 - ms(15), ms(115));
		const float hit17 = _m.peak(at17 - ms(15), ms(115));
		std::cout << "  playback: added trig " << hit5 << " (before " << before5 << "), volume-locked step " << hit17 << '\n';
		require(hit5 > 0.03f && hit5 > 3.0f * before5, "trig added while playing was not heard");
		require(hit17 < 0.02f && hit17 < 0.2f * hit5, "step locked to volume 0 was not silent");

		md::RamPatternView published;
		require(bridge.latestPattern(published) && published.pattern == 0 && published.rowCount == 1
			&& published.rows[0].values[16] == 0, "published pattern does not show the lock");
		bridge.watchPattern(md::RamBridge::g_watchNone);
	}

	void testThreadedEdits(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto& l = bridge.layout();
		constexpr int pattern = 5, count = 3000;
		const auto make = [&](const int _i)
		{
			md::RamEdit e;
			e.pattern = pattern;
			e.track = static_cast<uint8_t>((_i * 3 + _i / 7) % l.tracks);
			e.param = static_cast<uint8_t>((_i * 7) % 11);
			e.step = static_cast<uint8_t>((_i * 5) % 16);
			e.value = static_cast<uint8_t>(_i % 128);
			e.kind = _i % 3 == 2 ? md::RamEdit::Kind::Unlock : md::RamEdit::Kind::Lock;
			return e;
		};

		// The expected result from a plain model: rows keyed by (track, parameter), 64 values each.
		static md::RamPatternView before, after;
		bridge.readPattern(mem, pattern, before);
		std::map<std::pair<int, int>, std::array<uint8_t, 64>> model;
		for(int r = 0; r < before.rowCount; ++r)
			model[{before.rows[r].track, before.rows[r].param}] = before.rows[r].values;
		const int length = before.length >= 1 && before.length <= 64 ? before.length : 64;
		uint32_t expectRefused = 0;
		for(int i = 0; i < count; ++i)
		{
			const auto e = make(i);
			const std::pair<int, int> key{e.track, e.param};
			auto it = model.find(key);
			if(e.kind == md::RamEdit::Kind::Lock)
			{
				if(it == model.end())
				{
					if(static_cast<int>(model.size()) >= l.lockRows)
					{
						++expectRefused;
						continue;
					}
					std::array<uint8_t, 64> empty;
					empty.fill(0xff);
					it = model.emplace(key, empty).first;
				}
				it->second[e.step] = e.value;
			}
			else if(it != model.end())
			{
				it->second[e.step] = 0xff;
				if(std::all_of(it->second.begin(), it->second.begin() + length, [](const uint8_t _v) { return _v == 0xff; }))
					model.erase(it);
			}
		}

		const auto applied0 = bridge.appliedCount(), refused0 = bridge.refusedCount();
		std::atomic<bool> done{false};
		std::thread producer([&]
		{
			for(int i = 0; i < count; ++i)
				while(!bridge.submit(make(i)))
					std::this_thread::yield();
			done = true;
		});
		while(!done || bridge.appliedCount() + bridge.refusedCount() - applied0 - refused0 < static_cast<uint32_t>(count))
			_m.render(256);
		producer.join();

		bridge.readPattern(mem, pattern, after);
		require(static_cast<int>(model.size()) == after.rowCount, "threaded edits: row count differs from the model");
		int r = 0;
		for(const auto& [key, values] : model)
		{
			const auto& row = after.rows[static_cast<size_t>(r++)];
			require(row.track == key.first && row.param == key.second && row.values == values,
				"threaded edits: row " + std::to_string(r - 1) + " differs from the model");
		}
		require(bridge.refusedCount() - refused0 == expectRefused, "threaded edits: refusals differ from the model");
		if(l.locksUsed)
			require(mem.read8(l.patternBase + pattern * l.patternStride + l.locksUsed) == after.rowCount,
				"threaded edits: MM row count byte");
		std::cout << "  threaded: " << count << " edits, " << expectRefused << " refused for want of a free row, "
			<< after.rowCount << " rows\n";
	}

	// MD: a pattern's per-track accent, slide and swing words for steps 1-32, outside its two records.
	constexpr uint32_t g_mdTrackWords = 0x16bdc0;
	constexpr uint32_t g_mdTrackWordsStride = 0xcc;

	// Everything a length edit may touch: the pattern's records, and on the MD its per-track words.
	std::vector<uint8_t> lengthBytes(Machine& _m, const int _pattern)
	{
		auto mem = _m.memory();
		auto bytes = _m.bridge().readPatternBytes(mem, _pattern);
		if(_m.model() == md::MachineModel::Machinedrum)
			for(uint32_t i = 0; i < g_mdTrackWordsStride; ++i)
				bytes.push_back(mem.read8(g_mdTrackWords + static_cast<uint32_t>(_pattern) * g_mdTrackWordsStride + i));
		return bytes;
	}

	void writeLengthBytes(Machine& _m, const int _pattern, const std::vector<uint8_t>& _bytes)
	{
		auto mem = _m.memory();
		auto& bridge = _m.bridge();
		bridge.writePatternBytes(mem, _pattern, _bytes);
		if(_m.model() != md::MachineModel::Machinedrum)
			return;
		const auto& l = bridge.layout();
		for(uint32_t i = 0; i < g_mdTrackWordsStride; ++i)
			mem.write8(g_mdTrackWords + static_cast<uint32_t>(_pattern) * g_mdTrackWordsStride + i,
				_bytes[l.patternBytes + l.extBytes + i]);
	}

	// Puts back what lengthBytes() read, through the bridge for the length, so the MM's copies of it follow.
	void restoreLengthBytes(Machine& _m, const int _pattern, const std::vector<uint8_t>& _bytes)
	{
		writeLengthBytes(_m, _pattern, _bytes);
		auto mem = _m.memory();
		const auto& l = _m.bridge().layout();
		_m.bridge().setLength(mem, _pattern, std::clamp<int>(_bytes[l.length], md::RamBridge::g_minLength, l.steps));
	}

	std::string firstDifference(const std::vector<uint8_t>& _a, const std::vector<uint8_t>& _b)
	{
		for(size_t i = 0; i < std::min(_a.size(), _b.size()); ++i)
			if(_a[i] != _b[i])
				return "byte " + std::to_string(i) + ": " + std::to_string(_a[i]) + " vs " + std::to_string(_b[i]);
		return _a.size() == _b.size() ? "none" : "sizes";
	}

	md::RamEdit lengthEdit(const int _pattern, const int _length)
	{
		md::RamEdit e;
		e.kind = md::RamEdit::Kind::Length;
		e.pattern = static_cast<uint8_t>(_pattern);
		e.value = static_cast<uint8_t>(_length);
		return e;
	}

	// The panel's scale setup: Function and Scale open it, Up and Down step the length, and on the MD Right moves to
	// the scale, where Up adds a page.
	void scaleSetup(Machine& _m, const std::vector<PanelControl>& _keys)
	{
		_m.hold(PanelControl::Function);
		_m.press(PanelControl::Scale);
		_m.release();
		for(const auto key : _keys)
			_m.press(key);
		_m.press(PanelControl::Exit);
	}

	// A length set through the bridge leaves the bytes the panel's scale setup leaves. On the MD the pattern starts on
	// one page, every step of the first record distinct and the second record full of other bytes, so every step a new
	// page takes, or keeps, is checked; the second record's trigs are there on both new pages, on neither, or on one.
	void testLength(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto& l = bridge.layout();
		const bool mdModel = _m.model() == md::MachineModel::Machinedrum;
		constexpr int pattern = 0;
		const auto original = lengthBytes(_m, pattern);
		const auto base = l.patternBase + static_cast<uint32_t>(pattern) * l.patternStride;
		const auto ext = l.extBase + static_cast<uint32_t>(pattern) * l.extStride;

		uint32_t seed = 12345;
		const auto next = [&seed] { seed = seed * 1103515245u + 12345u; return static_cast<uint8_t>(seed >> 16); };
		if(mdModel)
		{
			for(uint32_t i = 0; i < 0x40; ++i)
			{
				mem.write8(base + i, next());	// trigs, steps 1-32
				mem.write8(ext + i, next());	// and 33-64
			}
			for(uint32_t i = 0; i < 12; ++i)
			{
				mem.write8(base + 0x80 + i, next());	// accent, slide and swing words
				mem.write8(ext + 0x40 + i, next());
			}
			for(uint32_t i = 0; i < 0xc0; ++i)
			{
				mem.write8(g_mdTrackWords + pattern * g_mdTrackWordsStride + 0x0c + i, next());
				mem.write8(ext + 0x84c + i, next());
			}
			// Three lock rows, every step of the first record locked to its own value and the second record's cells
			// to others.
			for(uint32_t i = 0; i < 0x40; ++i)
				mem.write8(base + 0x40 + i, 0);
			mem.write8(base + 0x40 + 3, 0x07);
			for(int r = 0; r < 3; ++r)
				for(int s = 0; s < 32; ++s)
				{
					mem.write8(base + 0x96 + static_cast<uint32_t>(r * 32 + s), static_cast<uint8_t>(r * 32 + s));
					mem.write8(ext + 0x4c + static_cast<uint32_t>(r * 32 + s), next() & 0x7f);
				}
			mem.write8(base + 0x93, 0);	// one page
			mem.write8(base + l.length, 16);
		}

		// The seeds: the second record's trigs on both new pages, on neither, on the third page or on the fourth.
		std::vector<std::vector<uint8_t>> seeds{lengthBytes(_m, pattern)};
		if(mdModel)
		{
			for(const uint32_t clear : {0xffffffffu, 0x0000ffffu, 0xffff0000u})
			{
				auto bytes = seeds.front();
				for(uint32_t t = 0; t < 16; ++t)
					for(uint32_t i = 0; i < 4; ++i)
						if(clear >> (8 * (3 - i)) & 0xff)
							bytes[l.patternBytes + t * 4 + i] = 0;
				seeds.push_back(bytes);
			}
		}

		struct Case
		{
			size_t seed;
			std::vector<PanelControl> keys;	// they leave the cursor on the length, where it starts
			std::vector<int> lengths;
		};
		std::vector<Case> cases;
		using P = PanelControl;
		if(mdModel)
		{
			// One page to four, then the length down 20; one page to three, then down 8; down within the page.
			std::vector<P> four{P::Right, P::Up, P::Up, P::Up, P::Left};
			four.insert(four.end(), 20, P::Down);
			std::vector<P> three{P::Right, P::Up, P::Up, P::Left};
			three.insert(three.end(), 8, P::Down);
			for(size_t i = 0; i < seeds.size(); ++i)
				cases.push_back({i, four, {64, 44}});
			cases.push_back({1, three, {40}});
			cases.push_back({0, three, {40}});
			cases.push_back({0, {P::Down, P::Down, P::Down}, {13}});
		}
		else
		{
			cases.push_back({0, std::vector<P>(13, P::Down), {51}});
			cases.push_back({0, {P::Right, P::Down, P::Down, P::Left, P::Up}, {33}});
		}
		for(const auto& c : cases)
		{
			const auto& seeded = seeds[c.seed];
			writeLengthBytes(_m, pattern, seeded);
			scaleSetup(_m, c.keys);
			const auto panel = lengthBytes(_m, pattern);
			require(panel != seeded, "the panel's scale setup changed nothing");
			md::RamPatternView view;
			bridge.readPattern(mem, pattern, view);
			require(view.length == c.lengths.back(), "the panel left length " + std::to_string(view.length));

			writeLengthBytes(_m, pattern, seeded);
			for(const auto length : c.lengths)
				_m.submit(lengthEdit(pattern, length));
			_m.render(512);
			const auto mine = lengthBytes(_m, pattern);
			require(mine == panel, "length " + std::to_string(c.lengths.back()) + " on seed " + std::to_string(c.seed)
				+ " through the bridge differs from the panel's, first at " + firstDifference(mine, panel));
		}
		restoreLengthBytes(_m, pattern, original);
		std::cout << "  length: " << cases.size() << " scale setup edits, identical bytes\n";
	}

	// The machine's SET STATUS message choosing the pattern it plays, as the board sends it.
	std::vector<uint8_t> selectPattern(Machine& _m, const int _pattern)
	{
		const auto body = md::midiProtocol::selectPattern(_m.model(), _pattern);
		std::vector<uint8_t> message{0xf0};
		message.insert(message.end(), body.begin(), body.end());
		message.push_back(0xf7);
		return message;
	}

	// The steps the sequencer publishes over _seconds, each once as it is reached.
	std::vector<int> watchSteps(Machine& _m, const double _seconds)
	{
		std::vector<int> steps;
		for(uint32_t done = 0; done < _seconds * md::g_samplerate; done += 256)
		{
			_m.render(256);
			const auto step = _m.bridge().latestPlay().step;
			if(steps.empty() || steps.back() != step)
				steps.push_back(step);
		}
		return steps;
	}

	std::string listSteps(const std::vector<int>& _steps)
	{
		std::string out;
		for(const auto s : _steps)
			out += (out.empty() ? "" : " ") + std::to_string(s + 1);
		return out;
	}

	// A length changed while the pattern plays: shorter, with the sequencer already past the new end; longer; and on
	// the MD past step 32, into a page the bridge adds.
	void testLengthWhilePlaying(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		constexpr int pattern = 0;
		const auto original = lengthBytes(_m, pattern);
		require(bridge.readPlay(mem).pattern == pattern, "expected pattern 1 to be the machine's");
		require(bridge.setLength(mem, pattern, 16) != md::RamEditResult::OutOfRange, "length 16");
		// The MD takes a pattern's length as it starts over, so the change waits for a cycle at 16 first.
		_m.press(PanelControl::Play);
		_m.untilStep(1);
		_m.untilStep(0);
		_m.untilStep(11);
		_m.submit(lengthEdit(pattern, 8));
		const auto shorter = watchSteps(_m, 4.0);
		_m.submit(lengthEdit(pattern, 24));
		const auto longer = watchSteps(_m, 5.0);
		_m.submit(lengthEdit(pattern, 40));
		const auto paged = watchSteps(_m, 9.0);
		_m.press(PanelControl::Stop);
		_m.seconds(0.3);
		std::cout << "  length while playing: 16 -> 8 at step 12: " << listSteps(shorter) << '\n';
		std::cout << "  8 -> 24: " << listSteps(longer) << '\n';
		std::cout << "  24 -> 40: " << listSteps(paged) << '\n';

		// Within a cycle or two the sequencer keeps to each new length.
		const auto top = [](const std::vector<int>& _v, const size_t _tail)
		{
			return *std::max_element(_v.end() - static_cast<std::ptrdiff_t>(std::min(_tail, _v.size())), _v.end());
		};
		const auto keeps = [&](const std::vector<int>& _steps, const int _length)
		{
			const auto last = top(_steps, static_cast<size_t>(_length) + 1);
			require(last == _length - 1, "at length " + std::to_string(_length) + " the sequencer's last step was "
				+ std::to_string(last + 1));
		};
		keeps(shorter, 8);
		keeps(longer, 24);
		keeps(paged, 40);
		restoreLengthBytes(_m, pattern, original);
	}

	// An edit to a pattern the machine is not playing: the playing pattern and its sequence go on as they were, the
	// edit stays, and the machine plays it once it is chosen, at the playing pattern's end.
	void testOtherPattern(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto& l = bridge.layout();
		constexpr int playing = 0, other = 7;
		const auto originalPlaying = lengthBytes(_m, playing);
		const auto originalOther = lengthBytes(_m, other);

		// Both emptied, so that nothing but the edit is heard once the other pattern plays; the playing one keeps
		// its length, which the MD would otherwise take only as the pattern starts over.
		md::RamPatternView view;
		bridge.readPattern(mem, playing, view);
		const int length = view.length;
		for(int t = 0; t < l.tracks; ++t)
		{
			for(int s = 0; s < 64; ++s)
			{
				bridge.setTrig(mem, playing, t, s, false);
				bridge.setTrig(mem, other, t, s, false);
			}
		}
		bridge.setLength(mem, other, 16);
		const auto emptied = lengthBytes(_m, playing);

		_m.press(PanelControl::Play);
		_m.untilStep(2);
		// A trig on step 5 and a hundred locks, on a pattern that is not playing.
		auto trig = edit(md::RamEdit::Kind::Trig, 0, 4);
		trig.pattern = other;
		trig.note = 0x30;
		_m.submit(trig);
		for(int i = 0; i < 100; ++i)
		{
			auto lock = edit(md::RamEdit::Kind::Lock, 0, 4);
			lock.pattern = other;
			lock.param = static_cast<uint8_t>(i % 8);
			lock.value = static_cast<uint8_t>(i);
			_m.submit(lock);
		}
		const auto steps = watchSteps(_m, 4.0);
		require(bridge.latestPlay().pattern == playing, "the playing pattern changed");
		for(size_t i = 1; i < steps.size(); ++i)
			require(steps[i] == (steps[i - 1] + 1) % length, "the sequence skipped while another pattern was edited: "
				+ listSteps(steps));
		require(lengthBytes(_m, playing) == emptied, "an edit to another pattern changed the playing one");
		bridge.readPattern(mem, other, view);
		require(view.trigs[0] == 0x10 && view.rowCount == 8 && view.rows[0].values[4] == 96,
			"the other pattern does not hold the edits");

		// Chosen while playing, it starts at the playing pattern's end and plays the trig.
		_m.sysex(selectPattern(_m, other));
		int lastStep = -1;
		for(uint32_t waited = 0; bridge.latestPlay().pattern != other; waited += 256)
		{
			require(waited < 12 * md::g_samplerate, "the chosen pattern did not start");
			lastStep = bridge.latestPlay().step;
			_m.render(256);
		}
		require(lastStep >= length - 2, "the chosen pattern started at step " + std::to_string(lastStep + 1)
			+ " of the playing one's " + std::to_string(length) + ", not at its end");
		_m.startRecording();
		const auto at1 = _m.untilStep(0);
		const auto at5 = _m.untilStep(4);
		_m.seconds(0.2);
		_m.stopRecording();
		_m.press(PanelControl::Stop);
		_m.seconds(0.3);
		const auto ms = [](const int _ms) { return static_cast<size_t>(_ms * md::g_samplerate / 1000); };
		const float before = _m.peak(at1, at5 - ms(20) - at1), hit = _m.peak(at5 - ms(15), ms(115));
		std::cout << "  other pattern: 100 edits while pattern 1 played, " << steps.size() << " steps in order; "
			<< "chosen at step " << lastStep + 1 << " of " << length << ", its trig " << hit << " (before " << before
			<< ")\n";
		require(hit > 0.03f && hit > 3.0f * before, "the edited pattern's trig was not heard");
		bridge.readPattern(mem, other, view);
		require(view.trigs[0] == 0x10 && view.rowCount == 8, "the edits did not stay once the pattern played");

		_m.sysex(selectPattern(_m, playing));
		_m.seconds(0.1);
		restoreLengthBytes(_m, playing, originalPlaying);
		restoreLengthBytes(_m, other, originalOther);
		require(bridge.readPlay(mem).pattern == playing, "pattern 1 not chosen again");
	}

	// SET STATUS chooses the pattern at once while stopped, whatever the panel shows: the scale setup, record mode.
	void testSelectPattern(Machine& _m)
	{
		auto& bridge = _m.bridge();
		const auto select = [&](const int _pattern, const std::string& _when)
		{
			_m.sysex(selectPattern(_m, _pattern));
			_m.seconds(0.05);
			require(bridge.latestPlay().pattern == _pattern, "SET STATUS did not choose pattern "
				+ std::to_string(_pattern + 1) + " " + _when);
		};
		select(3, "while stopped");
		_m.hold(PanelControl::Function);
		_m.press(PanelControl::Scale);
		_m.release();
		select(127, "with the scale setup open");
		_m.press(PanelControl::Exit);
		_m.press(PanelControl::Record);
		select(64, "in record mode");
		_m.press(PanelControl::Record);
		select(0, "back");
		std::cout << "  SET STATUS chose patterns 4, 128 and 65 stopped, in the scale setup and in record mode\n";
	}

	// The working kit: a name, a known machine on every track, and a knob turn on the panel lands on the first
	// synthesis parameter of the track being edited (track 1 after boot) and nowhere else.
	void testKit(Machine& _machine)
	{
		auto& bridge = _machine.bridge();
		auto mem = _machine.memory();
		const auto& l = bridge.layout();
		md::RamKitView before, after;
		bridge.readKit(mem, before);
		require(before.name[0] != 0, "kit has no name");
		for(int t = 0; t < l.tracks; ++t)
		{
			const auto machine = before.machines[static_cast<size_t>(t)];
			require(_machine.model() == md::MachineModel::Monomachine ? machine < 64 : machine < 256,
				"track " + std::to_string(t + 1) + " machine id out of range");
			for(uint32_t p = 0; p < l.kitParamCount; ++p)
				require(before.params[static_cast<size_t>(t)][p] <= 127, "kit parameter out of range");
		}
		const auto knob = before.params[0][0];
		const int turn = knob > 100 ? -3 : 3;
		_machine.turn(PanelEncoder::DataEntryA, turn);
		bridge.readKit(mem, after);
		require(after.params[0][0] == knob + turn, "knob A turn did not land on track 1 parameter 0");
		auto expect = before.params;
		expect[0][0] = after.params[0][0];
		require(after.params == expect && after.machines == before.machines, "knob A turn changed other kit bytes");
		std::cout << "  kit \"" << before.name.data() << "\": track 1 machine " << before.machines[0] << ", knob A "
			<< static_cast<int>(knob) << " -> " << static_cast<int>(after.params[0][0]) << '\n';
		_machine.turn(PanelEncoder::DataEntryA, -turn);
	}

	// Accent, slide, swing, scale, MM trig blocks and notes; tempo, machine and kit by SysEx.

	size_t ms(const int _ms)
	{
		return static_cast<size_t>(_ms * md::g_samplerate / 1000);
	}

	std::string firstDiffs(const std::vector<uint8_t>& _a, const std::vector<uint8_t>& _b)
	{
		std::string out;
		int n = 0;
		for(size_t i = 0; i < std::min(_a.size(), _b.size()) && n < 8; ++i)
		{
			if(_a[i] == _b[i])
				continue;
			char text[32];
			std::snprintf(text, sizeof(text), " +%zx:%02x/%02x", i, _a[i], _b[i]);
			out += text;
			++n;
		}
		if(_a.size() != _b.size())
			out += " (sizes differ)";
		return out;
	}

	md::RamEdit fieldEdit(const md::RamEdit::Kind _kind, const int _track, const int _step, const int _param,
		const int _value, const bool _on = true)
	{
		auto e = edit(_kind, _track, _step);
		e.param = static_cast<uint8_t>(_param);
		e.value = static_cast<uint8_t>(_value);
		e.on = _on;
		return e;
	}

	bool flagBit(Machine& _m, const int _track, const int _step, const md::RamFlag _flag)
	{
		static md::RamPatternView view;
		auto mem = _m.memory();
		_m.bridge().readPattern(mem, 0, view);
		const auto f = static_cast<size_t>(_flag);
		const auto mask = _track == md::RamEdit::g_allTracks ? view.flagsAll[f]
			: view.flags[f][static_cast<size_t>(_track)];
		return mask >> _step & 1;
	}

	void submitAll(Machine& _m, const std::vector<md::RamEdit>& _edits)
	{
		auto& bridge = _m.bridge();
		const auto refused = bridge.refusedCount();
		for(const auto& e : _edits)
			_m.submit(e);
		_m.render(512);
		require(bridge.refusedCount() == refused, "an edit was refused");
	}

	template<typename T> void sendSysex(Machine& _m, const T& _body)
	{
		synthLib::SMidiEvent e(synthLib::MidiEventSource::Host);
		e.sysex.push_back(0xf0);
		e.sysex.insert(e.sysex.end(), _body.begin(), _body.end());
		e.sysex.push_back(0xf7);
		require(_m.hardware().sendMidi(e), "SysEx rejected");
		_m.seconds(0.3);
	}

	std::vector<uint8_t> command(const md::MachineModel _model, const std::initializer_list<uint8_t> _args)
	{
		const uint8_t product = _model == md::MachineModel::Monomachine ? 3 : 2;
		std::vector<uint8_t> body{0x00, 0x20, 0x3c, product, 0x00};
		body.insert(body.end(), _args.begin(), _args.end());
		return body;
	}

	// Pattern 1 emptied through the bridge: no trigs and no locks, and on the MM none of the other trig blocks a sound
	// track plays either.
	void clearPattern(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto& l = bridge.layout();
		static md::RamPatternView view;
		bridge.readPattern(mem, 0, view);
		for(int t = 0; t < l.tracks; ++t)
			for(int s = 0; s < 64; ++s)
				if(view.trigs[static_cast<size_t>(t)] >> s & 1)
					bridge.setTrig(mem, 0, t, s, false);
		bridge.readPattern(mem, 0, view);
		for(int r = view.rowCount - 1; r >= 0; --r)
		{
			const auto& row = view.rows[static_cast<size_t>(r)];
			for(int s = 0; s < 64; ++s)
				if(row.values[static_cast<size_t>(s)] != 0xff)
					bridge.clearLock(mem, 0, row.track, row.param, s);
		}
		if(_m.model() == md::MachineModel::Monomachine)
		{
			for(const auto block : {md::RamMmTrig::Filter, md::RamMmTrig::Lfo, md::RamMmTrig::Off, md::RamMmTrig::Note})
				for(int t = 0; t < l.tracks; ++t)
					for(int s = 0; s < 64; ++s)
						bridge.setMmTrig(mem, 0, t, s, block, false);
		}
		bridge.readPattern(mem, 0, view);
		require(view.rowCount == 0 && view.trigs == decltype(view.trigs){}, "pattern 1 not emptied");
	}

	// The panel's accent, slide and swing screens, then the same through the bridge: identical bytes. In each screen a
	// trig key flips a step of the page shown, in the pattern-wide mask while ALL shows, else in the current track's;
	// Right turns ALL off; Up raises the amount, accent by a level of 16 and swing by 1%.
	void testMdFlagsPanel(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		using Kind = md::RamEdit::Kind;
		constexpr auto all = md::RamEdit::g_allTracks;
		constexpr int accent = static_cast<int>(md::RamFlag::Accent);
		constexpr int slide = static_cast<int>(md::RamFlag::Slide);
		constexpr int swing = static_cast<int>(md::RamFlag::Swing);
		const auto original = bridge.readPatternBytes(mem, 0);
		bridge.setScale(mem, 0, 3);
		const auto start = bridge.readPatternBytes(mem, 0);
		static md::RamPatternView view;
		bridge.readPattern(mem, 0, view);
		require(view.flagsAllOn == 7, "expected ALL on for every flag");
		const int level = view.accentAmount >> 3;
		require(md::RamBridge::mdAccentValue(level) == view.accentAmount && level + 3 <= 15 && view.swing + 7 <= 80,
			"pattern 1 amounts do not suit the script");
		const std::vector<md::RamEdit> edits{
			fieldEdit(Kind::Flag, all, 1, accent, 0, !flagBit(_m, all, 1, md::RamFlag::Accent)),
			fieldEdit(Kind::FlagAll, 0, 0, accent, 0, false),
			fieldEdit(Kind::Flag, 2, 5, accent, 0, !flagBit(_m, 2, 5, md::RamFlag::Accent)),
			fieldEdit(Kind::AccentAmount, 0, 0, 0, md::RamBridge::mdAccentValue(level + 3)),
			fieldEdit(Kind::Flag, all, 32, slide, 0, !flagBit(_m, all, 32, md::RamFlag::Slide)),
			fieldEdit(Kind::FlagAll, 0, 0, slide, 0, false),
			fieldEdit(Kind::Flag, 2, 35, slide, 0, !flagBit(_m, 2, 35, md::RamFlag::Slide)),
			fieldEdit(Kind::Swing, 0, 0, 0, view.swing + 7),
			fieldEdit(Kind::FlagAll, 0, 0, swing, 0, false),
			fieldEdit(Kind::Flag, 2, 33, swing, 0, !flagBit(_m, 2, 33, md::RamFlag::Swing))};

		_m.press(PanelControl::Record);
		_m.hold(PanelControl::Function); _m.press(PanelControl::Trigger3); _m.release();	// track 3
		_m.hold(PanelControl::Function); _m.press(PanelControl::BankB); _m.release();		// accent
		_m.press(PanelControl::Trigger2);
		_m.press(PanelControl::Right);
		_m.press(PanelControl::Trigger6);
		for(int i = 0; i < 3; ++i)
			_m.press(PanelControl::Up);
		_m.press(PanelControl::Exit);
		_m.press(PanelControl::Scale);
		_m.press(PanelControl::Scale);														// page 3
		_m.hold(PanelControl::Function); _m.press(PanelControl::BankD); _m.release();		// slide
		_m.press(PanelControl::Trigger1);
		_m.press(PanelControl::Right);
		_m.press(PanelControl::Trigger4);
		_m.press(PanelControl::Exit);
		_m.hold(PanelControl::Function); _m.press(PanelControl::BankC); _m.release();		// swing
		for(int i = 0; i < 7; ++i)
			_m.press(PanelControl::Up);
		_m.press(PanelControl::Right);
		_m.press(PanelControl::Trigger2);
		_m.press(PanelControl::Exit);
		_m.press(PanelControl::Scale);
		_m.press(PanelControl::Scale);														// page 1
		_m.press(PanelControl::Record);
		_m.seconds(0.3);
		const auto panel = bridge.readPatternBytes(mem, 0);
		require(panel != start, "the panel changed nothing");

		bridge.writePatternBytes(mem, 0, start);
		submitAll(_m, edits);
		const auto viaBridge = bridge.readPatternBytes(mem, 0);
		require(viaBridge == panel,
			"MD accent, slide and swing differ from the panel's:" + firstDiffs(panel, viaBridge));
		bridge.writePatternBytes(mem, 0, original);
		std::cout << "  accent, slide, swing, ALL switches and amounts: identical bytes\n";
	}

	// The swing and accent screens' Up, from 50% to 80% and from 0 to 15: the stored values are mdSwingRaw()'s and
	// mdAccentValue()'s at every step, and stop at the top.
	void testMdSwingTable(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto& l = bridge.layout();
		const auto original = bridge.readPatternBytes(mem, 0);
		bridge.setSwing(mem, 0, 50);
		const auto addr = l.patternBase + l.swingAmount;
		const auto raw = [&]
		{
			uint32_t v = 0;
			for(uint32_t i = 0; i < 4; ++i)
				v = v << 8 | mem.read8(addr + i);
			return v;
		};
		_m.press(PanelControl::Record);
		_m.hold(PanelControl::Function); _m.press(PanelControl::BankC); _m.release();
		for(int percent = 51; percent <= 81; ++percent)
		{
			_m.press(PanelControl::Up);
			const auto expect = md::RamBridge::mdSwingRaw(std::min(percent, 80));
			require(raw() == expect, "swing " + std::to_string(percent) + "%: panel stored " + std::to_string(raw())
				+ ", expected " + std::to_string(expect));
		}
		_m.press(PanelControl::Exit);
		bridge.setAccentAmount(mem, 0, 0);
		_m.hold(PanelControl::Function); _m.press(PanelControl::BankB); _m.release();
		for(int level = 1; level <= 16; ++level)
		{
			_m.press(PanelControl::Up);
			const auto value = mem.read8(l.patternBase + l.accentAmount);
			require(value == md::RamBridge::mdAccentValue(std::min(level, 15)), "accent level " + std::to_string(level)
				+ ": panel stored " + std::to_string(value));
		}
		_m.press(PanelControl::Exit);
		_m.press(PanelControl::Record);
		bridge.writePatternBytes(mem, 0, original);
		std::cout << "  swing 51-80% and accent levels 1-15: the panel stores mdSwingRaw()'s and mdAccentValue()'s\n";
	}

	// The scale setup's scale field pressed once, then the same through the bridge: identical bytes, for every step up
	// with its page copies, a copy blocked by a trig, a step down and the wrap from 64 to 16.
	void testMdScalePanel(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto& l = bridge.layout();
		const auto original = bridge.readPatternBytes(mem, 0);

		// 16 steps with some of everything on them and nothing beyond.
		static md::RamPatternView view;
		bridge.setScale(mem, 0, 0);
		bridge.readPattern(mem, 0, view);
		for(int t = 0; t < l.tracks; ++t)
			for(int s = 16; s < 64; ++s)
				if(view.trigs[static_cast<size_t>(t)] >> s & 1)
					bridge.setTrig(mem, 0, t, s, false);
		bridge.setTrig(mem, 0, 0, 2, true);
		bridge.setTrig(mem, 0, 4, 9, true);
		bridge.setFlag(mem, 0, 3, 1, md::RamFlag::Accent, !flagBit(_m, 3, 1, md::RamFlag::Accent));
		bridge.setFlag(mem, 0, md::RamEdit::g_allTracks, 6, md::RamFlag::Slide, true);
		require(bridge.setLock(mem, 0, 4, 1, 9, 77) != md::RamEditResult::NoFreeRow, "no free lock row");

		// The cursor starts on the length; it stays on the scale from here on.
		_m.press(PanelControl::Record);
		_m.hold(PanelControl::Function); _m.press(PanelControl::Scale); _m.release();
		_m.press(PanelControl::Right);
		_m.press(PanelControl::Exit);
		const auto step = [&](const PanelControl _key, const int _scale, const std::string& _what)
		{
			const auto before = bridge.readPatternBytes(mem, 0);
			_m.hold(PanelControl::Function); _m.press(PanelControl::Scale); _m.release();
			_m.press(_key);
			_m.press(PanelControl::Exit);
			_m.seconds(0.3);
			const auto panel = bridge.readPatternBytes(mem, 0);
			require(panel[l.scale] == _scale && panel[l.length] == (_scale + 1) * 16, "panel scale " + _what);
			bridge.writePatternBytes(mem, 0, before);
			auto e = edit(md::RamEdit::Kind::Scale, 0, 0);
			e.value = static_cast<uint8_t>(_scale);
			submitAll(_m, {e});
			const auto viaBridge = bridge.readPatternBytes(mem, 0);
			require(viaBridge == panel, "scale " + _what + " differs from the panel's:" + firstDiffs(panel, viaBridge));
		};
		step(PanelControl::Up, 1, "16 to 32");
		step(PanelControl::Up, 2, "32 to 48");
		step(PanelControl::Up, 3, "48 to 64");
		step(PanelControl::Down, 2, "64 to 48");
		bridge.setTrig(mem, 0, 1, 60, true);
		step(PanelControl::Up, 3, "48 to 64 with a trig on step 61");
		step(PanelControl::Up, 0, "64 to 16");
		_m.press(PanelControl::Record);
		bridge.writePatternBytes(mem, 0, original);
		std::cout << "  scale 16-32-48-64, a blocked copy, down and the wrap: identical bytes\n";
	}

	// The MM's slide and swing screens (one track each), an off trig (FUNCTION + trig), a trig of one type (TRIG
	// SELECT) and a note changed by holding its trig, then the same through the bridge: identical bytes.
	void testMmPanel(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		using Kind = md::RamEdit::Kind;
		const auto original = bridge.readPatternBytes(mem, 0);
		// The grid shows the page the sequencer stopped on: stopped on step 2, steps 1-16.
		bridge.setScale(mem, 0, 0);
		const auto start = bridge.readPatternBytes(mem, 0);
		_m.press(PanelControl::Play);
		_m.untilStep(1);
		_m.press(PanelControl::Stop);
		static md::RamPatternView view, after;
		bridge.readPattern(mem, 0, view);
		require(view.notes[0][0] != 0xff && !(view.trigs[0] >> 6 & 1) && !(view.trigs[0] >> 8 & 1),
			"expected a trig on step 1 of track 1, none on steps 7 and 9");
		require(view.swing + 3 <= 80, "pattern 1 swing too high for the script");

		_m.press(PanelControl::Record);
		_m.press(PanelControl::Track1);
		_m.hold(PanelControl::Function); _m.press(PanelControl::BankD); _m.release();	// slide, track 1
		_m.press(PanelControl::Trigger6);
		_m.press(PanelControl::Exit);
		_m.press(PanelControl::Track2);
		_m.hold(PanelControl::Function); _m.press(PanelControl::BankC); _m.release();	// swing, track 2
		_m.press(PanelControl::Trigger4);
		for(int i = 0; i < 3; ++i)
			_m.press(PanelControl::Up);
		_m.press(PanelControl::Exit);
		_m.press(PanelControl::Track1);
		_m.hold(PanelControl::Function); _m.press(PanelControl::Trigger9); _m.release();	// off trig
		_m.press(PanelControl::TrigSelect);												// amp trigs only
		_m.press(PanelControl::Trigger7);
		for(int i = 0; i < 3; ++i)
			_m.press(PanelControl::TrigSelect);											// back to full trigs
		_m.hold(PanelControl::Trigger1); _m.press(PanelControl::Up); _m.press(PanelControl::Right); _m.release();
		_m.press(PanelControl::Record);
		_m.seconds(0.3);
		const auto panel = bridge.readPatternBytes(mem, 0);
		bridge.readPattern(mem, 0, after);
		const auto note = after.notes[0][0];
		require(note != view.notes[0][0], "holding the trig and pressing Right did not change the note:"
			+ firstDiffs(start, panel));

		bridge.writePatternBytes(mem, 0, start);
		const auto bit = [&](const md::RamFlag _flag, const int _track, const int _step)
		{
			return view.flags[static_cast<size_t>(_flag)][static_cast<size_t>(_track)] >> _step & 1;
		};
		submitAll(_m, {
			fieldEdit(Kind::Flag, 0, 5, static_cast<int>(md::RamFlag::Slide), 0, !bit(md::RamFlag::Slide, 0, 5)),
			fieldEdit(Kind::Flag, 1, 3, static_cast<int>(md::RamFlag::Swing), 0, !bit(md::RamFlag::Swing, 1, 3)),
			fieldEdit(Kind::Swing, 0, 0, 0, view.swing + 3),
			fieldEdit(Kind::MmTrig, 0, 8, static_cast<int>(md::RamMmTrig::Off), 0),
			fieldEdit(Kind::MmTrig, 0, 6, static_cast<int>(md::RamMmTrig::Amp), 0),
			fieldEdit(Kind::Note, 0, 0, 0, note)});
		const auto viaBridge = bridge.readPatternBytes(mem, 0);
		require(viaBridge == panel, "MM fields differ from the panel's:" + firstDiffs(panel, viaBridge));
		bridge.writePatternBytes(mem, 0, original);
		std::cout << "  slide, swing, off trig, amp trig and note " << static_cast<int>(view.notes[0][0]) << " -> "
			<< static_cast<int>(note) << ": identical bytes\n";
	}

	// A trigless trig (FUNCTION + trig twice) and a filter trig alone (trig select on filter), each given a note by
	// holding its trig and pressing Right; then the same through the bridge: identical bytes. The note changes and
	// nothing else: the trigless trig keeps the note trig alone, filter gets none.
	void testMmTriglessPanel(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		using Kind = md::RamEdit::Kind;
		const auto original = bridge.readPatternBytes(mem, 0);
		clearPattern(_m);
		bridge.setScale(mem, 0, 0);
		_m.press(PanelControl::Play);
		_m.untilStep(1);
		_m.press(PanelControl::Stop);
		_m.press(PanelControl::Record);
		_m.press(PanelControl::Track1);
		_m.press(PanelControl::Trigger1);	// a full trig before them
		_m.seconds(0.2);
		const auto start = bridge.readPatternBytes(mem, 0);
		_m.hold(PanelControl::Function); _m.press(PanelControl::Trigger5); _m.press(PanelControl::Trigger5); _m.release();
		_m.press(PanelControl::TrigSelect);
		_m.press(PanelControl::TrigSelect);	// filter trigs only
		_m.press(PanelControl::Trigger9);
		_m.press(PanelControl::TrigSelect);
		_m.press(PanelControl::TrigSelect);	// back to full trigs
		_m.hold(PanelControl::Trigger5); _m.press(PanelControl::Right); _m.release();
		_m.hold(PanelControl::Trigger9); _m.press(PanelControl::Right); _m.release();
		_m.press(PanelControl::Record);
		_m.seconds(0.3);
		const auto panel = bridge.readPatternBytes(mem, 0);
		static md::RamPatternView view;
		bridge.readPattern(mem, 0, view);
		const auto bit = [&](const md::RamMmTrig _block, const int _step)
		{
			return (view.mmTrigs[static_cast<size_t>(_block)][0] >> _step & 1) != 0;
		};
		const auto n5 = view.notes[0][4];
		const auto n9 = view.notes[0][8];
		require(n5 != 0xff && n9 != 0xff, "holding the trig and pressing Right gave no note");
		require(bit(md::RamMmTrig::Note, 4) && !bit(md::RamMmTrig::Amp, 4) && !bit(md::RamMmTrig::Filter, 4)
			&& !bit(md::RamMmTrig::Lfo, 4) && !bit(md::RamMmTrig::Off, 4), "step 5 is not a trigless trig");
		require(bit(md::RamMmTrig::Filter, 8) && !bit(md::RamMmTrig::Note, 8) && !bit(md::RamMmTrig::Amp, 8),
			"step 9 is not filter alone");

		bridge.writePatternBytes(mem, 0, start);
		submitAll(_m, {
			fieldEdit(Kind::MmTrig, 0, 4, static_cast<int>(md::RamMmTrig::Note), 0),
			fieldEdit(Kind::MmTrig, 0, 8, static_cast<int>(md::RamMmTrig::Filter), 0),
			fieldEdit(Kind::Note, 0, 4, 0, n5),
			fieldEdit(Kind::Note, 0, 8, 0, n9)});
		const auto viaBridge = bridge.readPatternBytes(mem, 0);
		require(viaBridge == panel, "trigless and filter notes differ from the panel's:" + firstDiffs(panel, viaBridge));
		bridge.writePatternBytes(mem, 0, original);
		std::cout << "  trigless trig and filter alone given notes " << static_cast<int>(n5) << " and "
			<< static_cast<int>(n9) << ": identical bytes\n";
	}

	// Track 1 alone with trigs on steps 5 and 9, step 9 accented at full amount: step 9 plays louder.
	void testMdAccentAudio(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto original = bridge.readPatternBytes(mem, 0);
		clearPattern(_m);
		bridge.setTempoMultiplier(mem, 0, 0);
		bridge.setSwing(mem, 0, 50);
		bridge.setTrig(mem, 0, 0, 4, true);
		bridge.setTrig(mem, 0, 0, 8, true);
		bridge.setFlagAll(mem, 0, md::RamFlag::Accent, true);
		for(int s = 0; s < 64; ++s)
			bridge.setFlag(mem, 0, md::RamEdit::g_allTracks, s, md::RamFlag::Accent, s == 8);
		const auto play = [&](const uint8_t _amount)
		{
			bridge.setAccentAmount(mem, 0, _amount);
			_m.press(PanelControl::Play);
			_m.startRecording();
			const auto at5 = _m.untilStep(4);
			const auto at9 = _m.untilStep(8);
			_m.seconds(0.2);
			_m.stopRecording();
			_m.press(PanelControl::Stop);
			_m.seconds(0.3);
			return std::make_pair(_m.peak(at5 - ms(15), ms(115)), _m.peak(at9 - ms(15), ms(115)));
		};
		const auto [plain0, accented0] = play(0);
		const auto [plain, accented] = play(127);
		std::cout << "  accent: step 5 " << plain << ", accented step 9 " << accented << " (amount 0: " << plain0
			<< ", " << accented0 << ")\n";
		require(plain > 0.03f && accented > 1.3f * plain, "the accented step was not louder");
		require(accented0 < 1.1f * plain0 && accented0 > 0.9f * plain0, "accent amount 0 changed the level");
		bridge.writePatternBytes(mem, 0, original);
	}

	// One hit on step 6, which swing moves: at 80% it plays 0.6 of a step later than at 50%.
	void testSwingAudio(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const bool mm = _m.model() == md::MachineModel::Monomachine;
		const auto original = bridge.readPatternBytes(mem, 0);
		clearPattern(_m);
		bridge.setTempoMultiplier(mem, 0, 0);
		bridge.setTrig(mem, 0, 0, 5, true, 0x30);
		if(mm)
		{
			bridge.setFlag(mem, 0, 0, 5, md::RamFlag::Swing, true);
		}
		else
		{
			bridge.setFlagAll(mem, 0, md::RamFlag::Swing, true);
			bridge.setFlag(mem, 0, md::RamEdit::g_allTracks, 5, md::RamFlag::Swing, true);
		}
		const auto onset = [&](const int _percent)
		{
			require(bridge.setSwing(mem, 0, _percent) != md::RamEditResult::OutOfRange, "swing amount");
			_m.press(PanelControl::Play);
			_m.startRecording();
			const auto at5 = _m.untilStep(4);
			_m.untilStep(8);
			_m.stopRecording();
			_m.press(PanelControl::Stop);
			_m.seconds(0.5);
			const auto& audio = _m.audio();
			const auto top = _m.peak(at5, audio.size() - at5);
			require(top > 0.02f, "swing: the hit on step 6 was not heard");
			require(_m.peak(at5 - ms(50), ms(50)) < 0.1f * top, "swing: not quiet before the hit");
			for(size_t i = at5; i < audio.size(); ++i)
				if(std::fabs(audio[i]) > 0.2f * top)
					return static_cast<double>(i - at5);
			return 0.0;
		};
		const double stepFrames = md::g_samplerate * 360.0 / bridge.readTempo(mem);
		const auto straight = onset(50);
		const auto swung = onset(80);
		const auto shift = (swung - straight) / stepFrames;
		std::cout << "  swing: step 6 starts " << straight << " frames after step 5 is seen at 50%, " << swung
			<< " at 80%: " << shift << " of a step later\n";
		require(shift > 0.5 && shift < 0.7, "swing 80% did not delay the swung step by about 0.6 of a step");
		bridge.writePatternBytes(mem, 0, original);
	}

	// MM: a note held by its envelope (HOLD at full) on step 5, with and without an off trig on step 7.
	void testMmOffAudio(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto original = bridge.readPatternBytes(mem, 0);
		clearPattern(_m);
		bridge.setTempoMultiplier(mem, 0, 0);
		bridge.setSwing(mem, 0, 50);
		bridge.setTrig(mem, 0, 0, 4, true, 0x30);
		bridge.setLock(mem, 0, 0, 8, 4, 0);		// ATK
		bridge.setLock(mem, 0, 0, 9, 4, 127);	// HOLD
		bridge.setLock(mem, 0, 0, 10, 4, 127);	// DEC
		bridge.setLock(mem, 0, 0, 11, 4, 0);	// REL
		const auto level = [&](const bool _off)
		{
			bridge.setMmTrig(mem, 0, 0, 6, md::RamMmTrig::Off, _off);
			_m.press(PanelControl::Play);
			_m.startRecording();
			const auto at6 = _m.untilStep(5);
			const auto at8 = _m.untilStep(7);
			_m.untilStep(9);
			_m.stopRecording();
			_m.press(PanelControl::Stop);
			_m.seconds(0.5);
			const auto held = _m.peak(at6, at8 - at6 - ms(30));
			const auto later = _m.peak(at8 + ms(30), ms(100));
			return std::make_pair(held, later);
		};
		const auto [held, without] = level(false);
		const auto [heldOff, with] = level(true);
		std::cout << "  off trig: held " << held << ", two steps later " << without << " without an off trig, " << with
			<< " with one (held " << heldOff << ")\n";
		require(held > 0.02f && without > 0.5f * held, "the note was not held");
		require(with < 0.2f * held && with < 0.25f * without, "the off trig did not end the note");
		bridge.writePatternBytes(mem, 0, original);
	}

	double stepFrames(Machine& _m)
	{
		_m.press(PanelControl::Play);
		_m.startRecording();
		const auto from = _m.untilStep(2);
		const auto to = _m.untilStep(10);
		_m.stopRecording();
		_m.press(PanelControl::Stop);
		return static_cast<double>(to - from) / 8.0;
	}

	// SET TEMPO (0x61): the sequencer runs at the new tempo at once, the tempo the bridge reads, and the view shows it.
	void testSysexTempo(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto model = _m.model();
		const auto original = bridge.readPatternBytes(mem, 0);
		bridge.setTempoMultiplier(mem, 0, 0);
		const auto before = bridge.readTempo(mem);
		const auto expect = [](const uint16_t _tempo) { return md::g_samplerate * 360.0 / _tempo; };
		const auto slow = stepFrames(_m);
		constexpr uint16_t tempo = 0x17 << 7 | 0x70;	// 127.33 bpm
		sendSysex(_m, md::midiProtocol::setTempo(model, tempo));
		require(bridge.readTempo(mem) == tempo, "SET TEMPO did not reach the tempo the sequencer runs at");
		bridge.watchPattern(0);
		_m.render(512);
		static md::RamPatternView view;
		require(bridge.latestPattern(view) && view.tempo == tempo, "the published view does not show the tempo");
		bridge.watchPattern(md::RamBridge::g_watchNone);
		const auto fast = stepFrames(_m);
		std::cout << "  tempo " << before / 24.0 << " bpm: " << slow << " frames a step (expected " << expect(before)
			<< "); SET TEMPO " << tempo / 24.0 << " bpm: " << fast << " (expected " << expect(tempo) << ")";
		if(model == md::MachineModel::Monomachine)
			std::cout << "; stored copy " << (mem.read8(0x100002) << 8 | mem.read8(0x100003));
		std::cout << '\n';
		require(std::fabs(slow / expect(before) - 1.0) < 0.02, "step length does not follow the tempo");
		require(std::fabs(fast / expect(tempo) - 1.0) < 0.02, "step length does not follow the SysEx tempo");
		sendSysex(_m, md::midiProtocol::setTempo(model, before));
		require(bridge.readTempo(mem) == before, "tempo not restored");
		bridge.writePatternBytes(mem, 0, original);
	}

	struct Sound
	{
		float peak = 0.0f;
		double crossings = 0.0;					// zero crossings a second
		std::array<double, 40> envelope{};		// RMS in 10 ms windows, scaled to sum 1
	};

	Sound measureSound(const std::vector<float>& _audio)
	{
		Sound s;
		const size_t window = md::g_samplerate / 100;
		double total = 0.0;
		for(size_t w = 0; w < s.envelope.size(); ++w)
		{
			double sum = 0.0;
			for(size_t i = w * window; i < std::min(_audio.size(), (w + 1) * window); ++i)
				sum += static_cast<double>(_audio[i]) * _audio[i];
			s.envelope[w] = std::sqrt(sum / window);
			total += s.envelope[w];
		}
		for(auto& e : s.envelope)
			e /= total > 0.0 ? total : 1.0;
		size_t crossings = 0;
		for(size_t i = 1; i < _audio.size(); ++i)
			if((_audio[i - 1] < 0.0f) != (_audio[i] < 0.0f))
				++crossings;
		s.crossings = static_cast<double>(crossings) * md::g_samplerate / static_cast<double>(_audio.size());
		for(const auto v : _audio)
			s.peak = std::max(s.peak, std::fabs(v));
		return s;
	}

	// How far apart two sounds are: the larger of the envelope distance and the log ratios of crossings and peaks.
	double soundDistance(const Sound& _a, const Sound& _b)
	{
		double envelope = 0.0;
		for(size_t i = 0; i < _a.envelope.size(); ++i)
			envelope += std::fabs(_a.envelope[i] - _b.envelope[i]);
		const auto ratio = [](const double _x, const double _y)
		{
			return std::fabs(std::log((_x + 1e-6) / (_y + 1e-6)));
		};
		return std::max({envelope, ratio(_a.crossings, _b.crossings), ratio(_a.peak, _b.peak)});
	}

	// ASSIGN MACHINE (0x5B) against a machine id written into the working kit: both leave the id in the kit, but only
	// the SysEx command changes the sound.
	void testSysexMachine(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto& l = bridge.layout();
		const auto model = _m.model();
		const bool mm = model == md::MachineModel::Monomachine;
		static md::RamKitView kit;
		bridge.readKit(mem, kit);
		const auto original = kit.machines[0];
		const uint8_t target = mm ? 1 : 2;	// MM GND-SIN, MD GND-NS
		require(original != target, "track 1 already plays the target machine");
		const auto hit = [&]
		{
			_m.startRecording();
			if(mm)
			{
				require(_m.hardware().sendMidi({synthLib::MidiEventSource::Host, 0x90, 60, 100}), "note on");
				_m.seconds(0.25);
				require(_m.hardware().sendMidi({synthLib::MidiEventSource::Host, 0x80, 60, 0}), "note off");
				_m.seconds(0.15);
			}
			else
			{
				_m.press(PanelControl::Trigger1);
				_m.seconds(0.3);
			}
			_m.stopRecording();
			_m.seconds(0.5);
			return measureSound(_m.audio());
		};
		const auto writeMachine = [&](const uint16_t _machine)
		{
			const auto addr = l.workingKit + l.kitMachines;
			for(uint32_t i = 0; i < l.kitMachineBytes; ++i)
				mem.write8(addr + i, static_cast<uint8_t>(_machine >> (8 * (l.kitMachineBytes - 1 - i))));
			bridge.readKit(mem, kit);
			require(kit.machines[0] == _machine, "machine id not written");
		};
		const auto first = hit();
		const auto again = hit();
		writeMachine(target);
		const auto written = hit();
		writeMachine(original);
		sendSysex(_m, md::midiProtocol::assignMachine(model, 0, target, true));
		bridge.readKit(mem, kit);
		require(kit.machines[0] == target, "ASSIGN MACHINE did not set the kit's machine id");
		const auto assigned = hit();
		const auto repeat = soundDistance(first, again);
		const auto byWrite = soundDistance(first, written);
		const auto bySysex = soundDistance(first, assigned);
		std::cout << "  machine " << original << " -> " << static_cast<int>(target) << ": sound distance " << repeat
			<< " repeated, " << byWrite << " after writing the id, " << bySysex << " after ASSIGN MACHINE (peaks "
			<< first.peak << ", " << written.peak << ", " << assigned.peak << "; crossings/s " << first.crossings
			<< ", " << written.crossings << ", " << assigned.crossings << ")\n";
		require(first.peak > 0.01f && assigned.peak > 0.01f, "no sound");
		require(byWrite < 2.0 * repeat + 0.1, "writing the machine id changed the sound");
		require(bySysex > 3.0 * byWrite + 0.3, "ASSIGN MACHINE did not change the sound");
	}

	// LOAD KIT (0x58) and SET STATUS kit (0x71 0x02) replace the working kit at once.
	void testSysexKit(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto model = _m.model();
		static md::RamKitView kit;
		const auto name = [&]
		{
			bridge.readKit(mem, kit);
			return std::string(kit.name.data());
		};
		const auto before = name();
		sendSysex(_m, command(model, {0x58, 0x01}));
		const auto one = name();
		sendSysex(_m, md::midiProtocol::loadKit(model, 2));
		const auto two = name();
		sendSysex(_m, command(model, {0x58, 0x00}));
		const auto zero = name();
		std::cout << "  kits: \"" << before << "\", LOAD KIT 2 \"" << one << "\", SET STATUS kit 3 \"" << two
			<< "\", LOAD KIT 1 \"" << zero << "\"\n";
		require(one != before && two != one && two != before, "the kit did not change");
		require(zero == before, "LOAD KIT 1 did not bring back the first kit");
	}

	void testSaveKit(Machine& _m)
	{
		auto& bridge = _m.bridge();
		auto mem = _m.memory();
		const auto model = _m.model();
		const auto& l = bridge.layout();
		constexpr uint8_t track = 1, param = 1;
		const auto saved = [&](const int _kit)
		{
			std::vector<uint8_t> bytes(l.kitBytes);
			for(uint32_t i = 0; i < l.kitBytes; ++i)
				bytes[i] = mem.read8(l.savedKits + static_cast<uint32_t>(_kit) * l.kitBytes + i);
			return bytes;
		};
		const auto number = [&] { return static_cast<int>(mem.read8(l.kitNumber)); };
		const auto value = [&] { return mem.read8(l.workingKit + l.kitParams + track * l.kitParamStride + param); };
		const auto turn = [&](const uint8_t _value)
		{
			const auto cc = md::automation::encodeParameterChange(model, {0, track, param, _value}, 0);
			require(cc.has_value(), "no controller for the parameter");
			synthLib::SMidiEvent e(synthLib::MidiEventSource::Host, (*cc)[0], (*cc)[1], (*cc)[2]);
			require(_m.hardware().sendMidi(e), "controller rejected");
			_m.seconds(0.02);
		};
		const auto select = [&](const int _pattern) { sendSysex(_m, md::midiProtocol::selectPattern(model, _pattern)); };

		// Every pattern brings its kit as it was saved.
		std::vector<std::vector<uint8_t>> kits;
		for(int k = 0; k < l.kits; ++k)
			kits.push_back(saved(k));
		for(const int p : {40, 21, 8, 0})
		{
			select(p);
			require(!bridge.isKitUnsaved(mem), "pattern " + std::to_string(p + 1) + " loaded a kit unlike its saved one");
		}
		const auto home = number();
		const auto own = value();
		const auto changed = static_cast<uint8_t>(own > 64 ? own - 30 : own + 30);

		// The machine's own SAVE KIT, then the same change saved through the bridge.
		turn(changed);
		require(value() == changed && bridge.isKitUnsaved(mem), "the change is not in the working kit");
		sendSysex(_m, command(model, {0x59, static_cast<uint8_t>(home)}));
		require(!bridge.isKitUnsaved(mem), "SAVE KIT left something unsaved");
		const auto machineSaved = saved(home);
		turn(own);
		sendSysex(_m, command(model, {0x59, static_cast<uint8_t>(home)}));
		require(saved(home) == kits[static_cast<size_t>(home)], "the first kit is not back");
		turn(changed);
		bridge.saveKit(home);
		_m.seconds(0.1);
		require(saved(home) == machineSaved, "the bridge saved another kit than SAVE KIT:"
			+ firstDiffs(saved(home), machineSaved));
		select(21);
		require(number() != home, "pattern 22 has the first one's kit");
		select(0);
		require(number() == home && value() == changed, "the saved change did not come back");
		turn(own);
		bridge.saveKit(home);
		_m.seconds(0.1);
		require(saved(home) == kits[static_cast<size_t>(home)], "the first kit is not back");

		// Playing one pattern after another, a sound changed all the way through and saved by itself: a kit may differ
		// from what it was in that one parameter, and in nothing else.
		bridge.setAutoSaveKit(true);
		_m.press(PanelControl::Play);
		int next = 0, changes = 0, sent = 0;
		for(const int p : {8, 21, 40})
		{
			synthLib::SMidiEvent e(synthLib::MidiEventSource::Host);
			const auto body = md::midiProtocol::selectPattern(model, p);
			e.sysex.push_back(0xf0);
			e.sysex.insert(e.sysex.end(), body.begin(), body.end());
			e.sysex.push_back(0xf7);
			require(_m.hardware().sendMidi(e), "SysEx rejected");
			const auto from = number();
			for(int waited = 0; number() == from; ++waited)
			{
				require(waited < 200, "the machine did not take the next pattern");
				turn(static_cast<uint8_t>(10 + next++ % 100));
				++sent;
				_m.seconds(0.05 + 0.007 * (next % 7));
			}
			++changes;
		}
		_m.press(PanelControl::Stop);
		_m.seconds(0.2);
		bridge.setAutoSaveKit(false);
		require(!bridge.isKitUnsaved(mem), "the last change was not saved by itself");
		const auto at = l.kitParams + track * l.kitParamStride + param - l.kitData;
		int touched = 0;
		for(int k = 0; k < l.kits; ++k)
		{
			auto now = saved(k);
			touched += now != kits[static_cast<size_t>(k)] ? 1 : 0;
			now[at] = kits[static_cast<size_t>(k)][at];
			require(now == kits[static_cast<size_t>(k)], "kit " + std::to_string(k + 1) + " was saved over with another:"
				+ firstDiffs(now, kits[static_cast<size_t>(k)]));
		}
		require(touched >= changes, "the kits played were not saved");
		std::cout << "  kits: saved as SAVE KIT does; " << changes << " kit changes while playing and " << sent
			<< " changes to a sound, " << touched << " kits saved by themselves, none over another\n";
		for(int k = 0; k < l.kits; ++k)
			for(uint32_t i = 0; i < l.kitBytes; ++i)
				mem.write8(l.savedKits + static_cast<uint32_t>(k) * l.kitBytes + i, kits[static_cast<size_t>(k)][i]);
		select(1);
		select(0);
	}

	void testFields(Machine& _m)
	{
		if(_m.model() == md::MachineModel::Machinedrum)
		{
			testMdFlagsPanel(_m);
			testMdSwingTable(_m);
			testMdScalePanel(_m);
			testMdAccentAudio(_m);
		}
		else
		{
			testMmPanel(_m);
			testMmTriglessPanel(_m);
			testMmOffAudio(_m);
		}
		testSwingAudio(_m);
		testSysexTempo(_m);
		testSysexMachine(_m);
		testSysexKit(_m);
		testSaveKit(_m);
	}

	bool run(const md::MachineModel _model, const char* _env, const Script& _script, const char* _name)
	{
		const auto* path = std::getenv(_env);
		if(!path || !*path)
		{
			std::cout << _name << ": skipped (" << _env << " not set)\n";
			return false;
		}
		std::cout << _name << ":\n";
		Machine machine(_model, path);
		machine.boot();
		require(machine.bridge().isAvailable(), "bridge not available on the supported image");
		testKit(machine);
		testSelectPattern(machine);
		testOtherPattern(machine);
		testLength(machine);
		testLengthWhilePlaying(machine);
		testPanelEquivalence(machine, _script);
		std::cout << "  panel locks and trig deletion: identical bytes\n";
		testPlayback(machine, _script);
		testThreadedEdits(machine);
		testFields(machine);
		return true;
	}
}

int main()
{
	try
	{
		const Script machinedrum{4, mdLocks, mdDeleteTrig, 8, 0, 17, 0x30};
		const Script monomachine{5, mmLocks, mmDeleteTrig, 1, 4, 13, 0x21};
		int ran = 0;
		ran += run(md::MachineModel::Machinedrum, "GEARMULATOR_MD_FIRMWARE_BIN", machinedrum, "Machinedrum") ? 1 : 0;
		ran += run(md::MachineModel::Monomachine, "GEARMULATOR_MM_FIRMWARE_BIN", monomachine, "Monomachine") ? 1 : 0;
		if(ran == 0)
		{
			std::cout << "mdRamBridgeFirmwareTest: SKIP (no firmware supplied)\n";
			return 77;
		}
		std::cout << "mdRamBridgeFirmwareTest: PASS\n";
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::cerr << "mdRamBridgeFirmwareTest: " << _e.what() << '\n';
		return 1;
	}
}
