// Firmware test for md::RamBridge, run for each machine whose ROM is supplied (GEARMULATOR_MD_FIRMWARE_BIN,
// GEARMULATOR_MM_FIRMWARE_BIN). Edits go through the bridge's queue and land in Device::processAudio, as they would
// in the plugin. Checks:
// - locks made on the emulated front panel, then made again through the bridge in another order, leave identical
//   pattern bytes;
// - deleting a trig that holds locks, from the panel and through the bridge, leaves identical pattern bytes;
// - while playing, a trig added two steps ahead is heard and a step locked to volume 0 is silent;
// - edits submitted from another thread while the machine runs match a plain model of the same rules.
#include "mdLib/mddevice.h"
#include "mdLib/mdpanel.h"
#include "mdLib/mdromloader.h"
#include "baseLib/filesystem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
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
		testPanelEquivalence(machine, _script);
		std::cout << "  panel locks and trig deletion: identical bytes\n";
		testPlayback(machine, _script);
		testThreadedEdits(machine);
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
