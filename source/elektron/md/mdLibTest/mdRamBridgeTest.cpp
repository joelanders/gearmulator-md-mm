// Unit test for md::RamBridge's lock-row bookkeeping, pattern lengths, its cross-thread queue and the accent, slide,
// swing, scale and MM trig and note fields, and saving the kit, on a plain byte array instead of emulated RAM.
// mdRamBridgeFirmwareTest checks the same rules against the real firmware.
#include "mdLib/mdrambridge.h"

#include <atomic>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
	void require(const bool _condition, const std::string& _message)
	{
		if(!_condition)
			throw std::runtime_error(_message);
	}

	class FakeMemory final : public md::RamBridgeMemory
	{
	public:
		// Up to the MD's internal SRAM, where its live tempo is.
		FakeMemory() : m_bytes(0x1002000, 0) {}
		uint8_t read8(const uint32_t _addr) override { return m_bytes.at(_addr); }
		void write8(const uint32_t _addr, const uint8_t _value) override { m_bytes.at(_addr) = _value; }
		std::vector<uint8_t> m_bytes;
	};

	// An empty pattern as the firmware leaves one: no trigs, no lock bits, every lock cell 0xff.
	void initPattern(FakeMemory& _mem, const md::RamBridgeLayout& _l, const int _pattern, const uint8_t _length)
	{
		const auto base = _l.patternBase + static_cast<uint32_t>(_pattern) * _l.patternStride;
		for(uint32_t i = 0; i < _l.patternBytes; ++i)
			_mem.write8(base + i, 0);
		for(uint32_t i = 0; i < _l.extBytes; ++i)
			_mem.write8(_l.extBase + static_cast<uint32_t>(_pattern) * _l.extStride + i, 0);
		for(int r = 0; r < _l.lockRows; ++r)
			for(int s = 0; s < _l.steps; ++s)
			{
				const auto addr = _l.model == md::MachineModel::Machinedrum
					? (s < 32 ? base + 0x96 + static_cast<uint32_t>(r * 32 + s)
						: _l.extBase + static_cast<uint32_t>(_pattern) * _l.extStride + 0x4c + static_cast<uint32_t>(r * 32 + s - 32))
					: base + 0x557 + static_cast<uint32_t>(r * 64 + s);
				_mem.write8(addr, 0xff);
			}
		if(_l.model == md::MachineModel::Monomachine)
			for(uint32_t i = 0; i < 6 * 64; ++i)
				_mem.write8(base + _l.notes + i, 0xff);
		_mem.write8(base + _l.length, _length);
	}

	using Result = md::RamEditResult;

	void testLockRows(const md::MachineModel _model)
	{
		FakeMemory mem;
		md::RamBridge bridge(_model);
		const auto& l = bridge.layout();
		const bool mm = _model == md::MachineModel::Monomachine;
		initPattern(mem, l, 3, 64);

		// Made out of order; the rows must come out sorted by track, then parameter.
		require(bridge.setLock(mem, 3, 4, 2, 0, 10) == Result::Ok, "lock (4,2)");
		require(bridge.setLock(mem, 3, 1, 9, 40, 20) == Result::Ok, "lock (1,9) step 41");
		require(bridge.setLock(mem, 3, 4, 0, 2, 30) == Result::Ok, "lock (4,0)");
		require(bridge.setLock(mem, 3, 0, 13, 0, 40) == Result::Ok, "lock (0,13)");
		require(bridge.setLock(mem, 3, 4, 0, 0, 50) == Result::Ok, "second step of (4,0)");
		require(bridge.setLock(mem, 3, 4, 0, 0, 50) == Result::NoChange, "repeated lock");
		require(bridge.setLock(mem, 3, 0, 0, 0, 128) == Result::OutOfRange, "value 128");

		md::RamPatternView view;
		bridge.readPattern(mem, 3, view);
		require(view.rowCount == 4, "four rows");
		const int expect[4][2] = {{0, 13}, {1, 9}, {4, 0}, {4, 2}};
		for(int r = 0; r < 4; ++r)
			require(view.rows[r].track == expect[r][0] && view.rows[r].param == expect[r][1], "row order " + std::to_string(r));
		require(view.rows[1].values[40] == 20, "step 41 value followed its row");
		require(view.rows[2].values[0] == 50 && view.rows[2].values[2] == 30, "two steps in one row");
		require(view.rows[3].values[0] == 10 && view.rows[3].values[1] == 0xff, "unlocked step is 0xff");

		// Mask layout: MD big-endian 32-bit word per track, MM byte p >> 3, bit p & 7.
		const auto base = l.patternBase + 3 * l.patternStride;
		if(mm)
		{
			require(mem.read8(base + l.lockMasks + 1) == 0x20, "MM mask byte for track 1 param 13");
			require(mem.read8(base + l.locksUsed) == 4, "MM row count byte");
		}
		else
		{
			require(mem.read8(base + l.lockMasks + 2) == 0x20, "MD mask byte for track 1 param 13");
			// Step 41 lives in the steps 33-64 record, row 1.
			require(mem.read8(l.extBase + 3 * l.extStride + 0x4c + 32 + 8) == 20, "MD step 41 in the second record");
		}

		// Clearing a row's last step removes the row; later rows move up and the last row is 0xff.
		require(bridge.clearLock(mem, 3, 1, 9, 40) == Result::Ok, "clear (1,9)");
		require(bridge.clearLock(mem, 3, 1, 9, 40) == Result::NoChange, "clear again");
		bridge.readPattern(mem, 3, view);
		require(view.rowCount == 3 && view.rows[1].track == 4 && view.rows[1].param == 0, "row removed and rows moved up");
		if(mm)
			require(mem.read8(base + l.locksUsed) == 3, "MM row count after removal");

		// Removing a trig removes its locks: (4,2) only had step 1, (4,0) keeps step 3.
		require(bridge.setTrig(mem, 3, 4, 0, true) == Result::Ok, "trig on");
		require(bridge.setTrig(mem, 3, 4, 0, true) == Result::NoChange, "trig on again");
		require(bridge.setTrig(mem, 3, 4, 0, false) == Result::Ok, "trig off");
		bridge.readPattern(mem, 3, view);
		require(view.rowCount == 2, "trig removal removed the emptied row");
		require(view.rows[1].track == 4 && view.rows[1].param == 0 && view.rows[1].values[0] == 0xff
			&& view.rows[1].values[2] == 30, "trig removal kept the other step");
		require(view.trigs[4] == 0, "trig cleared");

		if(mm)
		{
			require(bridge.setTrig(mem, 3, 1, 12, true, 0x3c) == Result::Ok, "MM trig on");
			for(const uint32_t block : {0x000u, 0x030u, 0x060u, 0x120u})
				require(mem.read8(base + block + 8 + 6) == 0x10, "MM trig block " + std::to_string(block));
			require(mem.read8(base + l.notes + 64 + 12) == 0x3c, "MM note");
			require(bridge.setTrig(mem, 3, 1, 12, false) == Result::Ok && mem.read8(base + l.notes + 64 + 12) == 0xff,
				"MM trig off clears the note");
		}

		// The row budget.
		initPattern(mem, l, 4, 64);
		int made = 0;
		for(int t = 0; t < l.tracks && made < l.lockRows; ++t)
			for(int p = 0; p < l.lockParams && made < l.lockRows; ++p, ++made)
				require(bridge.setLock(mem, 4, t, p, 0, 1) == Result::Ok, "filling rows");
		require(bridge.setLock(mem, 4, l.tracks - 1, l.lockParams - 1, 0, 1) == Result::NoFreeRow, "no free row");
		require(bridge.setLock(mem, 4, 0, 0, 5, 7) == Result::Ok, "existing row still takes values");
	}

	// Length: in range 2 to 64, the MD adding pages as its scale setup does, the MM setting its working copies of the
	// loaded pattern's length.
	void testLength(const md::MachineModel _model)
	{
		FakeMemory mem;
		md::RamBridge bridge(_model);
		const auto& l = bridge.layout();
		initPattern(mem, l, 6, 16);
		const auto base = l.patternBase + 6 * l.patternStride;
		require(bridge.setLength(mem, 6, 1) == Result::OutOfRange, "length 1");
		require(bridge.setLength(mem, 6, l.steps + 1) == Result::OutOfRange, "length past the steps");
		require(bridge.setLength(mem, 6, 16) == Result::NoChange, "same length");
		require(bridge.setLock(mem, 6, 0, 0, 0, 33) == Result::Ok && bridge.setTrig(mem, 6, 0, 0, true) == Result::Ok,
			"trig and lock on step 1");
		if(_model == md::MachineModel::Machinedrum)
		{
			// One page to three: with nothing on the pages added, each takes the first's steps, as the firmware does.
			require(bridge.setLength(mem, 6, 40) == Result::Ok, "length 40");
			require(mem.read8(base + 0x93) == 2 && mem.read8(base + l.length) == 40, "three pages, length 40");
			md::RamPatternView view;
			bridge.readPattern(mem, 6, view);
			require(view.length == 40 && view.trigs[0] == (1ull | 1ull << 16 | 1ull << 32),
				"step 1 copied to steps 17 and 33");
			require(view.rowCount == 1 && view.rows[0].values[16] == 33 && view.rows[0].values[32] == 33
				&& view.rows[0].values[48] == 0xff, "step 1's lock copied to steps 17 and 33");
			// A page with a trig on it, or after it, is left as it is.
			initPattern(mem, l, 8, 16);
			require(bridge.setTrig(mem, 8, 0, 0, true) == Result::Ok && bridge.setTrig(mem, 8, 3, 50, true) == Result::Ok,
				"trigs on steps 1 and 51");
			require(bridge.setLength(mem, 8, 64) == Result::Ok, "length 64");
			bridge.readPattern(mem, 8, view);
			require(view.trigs[0] == 1ull && view.trigs[3] == 1ull << 50, "a trig on step 51 blocks every copy");
			// Shorter keeps the pages.
			require(bridge.setLength(mem, 6, 12) == Result::Ok, "length 12");
			require(mem.read8(base + 0x93) == 2 && mem.read8(base + l.length) == 12, "pages kept");
			return;
		}
		// The MM plays the loaded pattern's length from copies of it.
		mem.write8(l.livePattern, 6);
		require(bridge.setLength(mem, 6, 40) == Result::Ok, "length 40");
		require(mem.read8(base + l.length) == 40 && mem.read8(0x2bda39) == 40 && mem.read8(0x2bda41) == 40
			&& mem.read8(0x2bda49) == 40, "length 40 in the record and the copies");
		require(bridge.setLength(mem, 7, 20) == Result::Ok && mem.read8(0x2bda39) == 40, "another pattern's length");
	}

	void testQueue(const md::MachineModel _model)
	{
		FakeMemory queued, direct;
		md::RamBridge viaQueue(_model), viaCalls(_model);
		const auto& l = viaQueue.layout();
		initPattern(queued, l, 5, 32);
		initPattern(direct, l, 5, 32);

		// A full queue refuses instead of waiting.
		md::RamEdit edit;
		edit.kind = md::RamEdit::Kind::Lock;
		edit.pattern = 5;
		for(uint32_t i = 0; i < md::RamBridge::g_queueSize; ++i)
			require(viaQueue.submit(edit), "submit within capacity");
		require(!viaQueue.submit(edit), "submit past capacity");
		viaQueue.service(queued, l.firmware, false, 256);
		require(viaQueue.appliedCount() == 0, "not ready: edits wait");
		// A block takes so many of them, and the blocks after it the rest.
		viaQueue.service(queued, l.firmware, true, 256);
		require(viaQueue.appliedCount() == md::RamBridge::g_editsPerBlock, "one block's share applied");
		for(uint32_t i = md::RamBridge::g_editsPerBlock; i < md::RamBridge::g_queueSize; i += md::RamBridge::g_editsPerBlock)
			viaQueue.service(queued, l.firmware, true, 256);
		require(viaQueue.appliedCount() == md::RamBridge::g_queueSize, "all applied");
		viaCalls.apply(direct, edit);
		require(viaQueue.isAvailable(), "available on the mapped image");

		// Any other image: edits are refused, memory is left alone and nothing is published.
		{
			FakeMemory other;
			initPattern(other, l, 5, 16);
			const auto before = other.m_bytes;
			const auto refused = viaQueue.refusedCount();
			const auto block = viaQueue.latestPlay().block;
			for(int i = 0; i < 3; ++i)
				require(viaQueue.submit(edit), "submit on another image");
			viaQueue.service(other, l.firmware ^ 1, true, 256);
			require(!viaQueue.isAvailable(), "unavailable on another image");
			require(viaQueue.refusedCount() == refused + 3, "edits refused on another image");
			require(other.m_bytes == before, "another image's memory untouched");
			require(viaQueue.latestPlay().block == block, "nothing published on another image");
			viaQueue.service(queued, l.firmware, true, 256);
			require(viaQueue.isAvailable(), "available again on the mapped image");
		}

		// Edits from another thread land in order and leave the same bytes as direct calls.
		const auto make = [&](const int _i)
		{
			md::RamEdit e;
			e.pattern = 5;
			e.track = static_cast<uint8_t>((_i * 3 + _i / 7) % l.tracks);
			e.param = static_cast<uint8_t>((_i * 7) % 11);
			e.step = static_cast<uint8_t>((_i * 5) % 32);
			e.value = static_cast<uint8_t>(_i % 128);
			e.kind = _i % 3 == 2 ? md::RamEdit::Kind::Unlock : md::RamEdit::Kind::Lock;
			return e;
		};
		constexpr int count = 20000;
		std::atomic<bool> done{false};
		std::thread producer([&]
		{
			for(int i = 0; i < count; ++i)
				while(!viaQueue.submit(make(i)))
					std::this_thread::yield();
			done = true;
		});
		const auto before = viaQueue.appliedCount() + viaQueue.refusedCount();
		while(!done || viaQueue.appliedCount() + viaQueue.refusedCount() - before < static_cast<uint32_t>(count))
			viaQueue.service(queued, l.firmware, true, 256);
		producer.join();
		for(int i = 0; i < count; ++i)
			viaCalls.apply(direct, make(i));
		require(viaQueue.readPatternBytes(queued, 5) == viaCalls.readPatternBytes(direct, 5), "queued edits match direct calls");

		// Published state.
		queued.write8(l.livePattern, 7);
		queued.write8(l.liveStep, 12);
		queued.write8(l.liveSongRow, 3);
		queued.write8(l.liveClock, 200);
		viaQueue.watchPattern(md::RamBridge::g_watchPlaying);
		md::RamPatternView view;
		require(!viaQueue.latestPattern(view), "nothing published before a watch");
		viaQueue.service(queued, l.firmware, true, 256);
		const auto play = viaQueue.latestPlay();
		require(play.pattern == 7 && play.step == 12 && play.songRow == 3 && play.clock == 200, "play state");
		require(viaQueue.latestPattern(view) && view.pattern == 7, "the playing pattern is published");
	}

	uint32_t get32(FakeMemory& _mem, const uint32_t _addr)
	{
		uint32_t value = 0;
		for(uint32_t i = 0; i < 4; ++i)
			value = value << 8 | _mem.read8(_addr + i);
		return value;
	}

	uint32_t cellAddr(const md::RamBridgeLayout& _l, const int _pattern, const int _row, const int _step)
	{
		const auto base = _l.patternBase + static_cast<uint32_t>(_pattern) * _l.patternStride;
		if(_l.model == md::MachineModel::Monomachine)
			return base + 0x557 + static_cast<uint32_t>(_row * 64 + _step);
		if(_step < 32)
			return base + 0x96 + static_cast<uint32_t>(_row * 32 + _step);
		return _l.extBase + static_cast<uint32_t>(_pattern) * _l.extStride + 0x4c
			+ static_cast<uint32_t>(_row * 32 + _step - 32);
	}

	uint64_t bits(const std::initializer_list<int> _steps)
	{
		uint64_t mask = 0;
		for(const auto s : _steps)
			mask |= uint64_t{1} << s;
		return mask;
	}

	// Accent, slide and swing, the amounts and the tempo multiplier, at the addresses found on the firmware. Edits for
	// the other machine's fields are refused.
	void testFields(const md::MachineModel _model)
	{
		FakeMemory mem;
		md::RamBridge bridge(_model);
		const auto& l = bridge.layout();
		constexpr int p = 9;
		constexpr auto all = md::RamEdit::g_allTracks;
		initPattern(mem, l, p, 64);
		const auto base = l.patternBase + p * l.patternStride;
		md::RamPatternView view;

		if(_model == md::MachineModel::Monomachine)
		{
			require(bridge.setFlag(mem, p, 0, 0, md::RamFlag::Accent, true) == Result::OutOfRange, "MM has no accent");
			require(bridge.setFlag(mem, p, all, 0, md::RamFlag::Slide, true) == Result::OutOfRange,
				"MM has no pattern-wide mask");
			require(bridge.setFlagAll(mem, p, md::RamFlag::Slide, true) == Result::OutOfRange, "MM has no all switch");
			require(bridge.setAccentAmount(mem, p, 10) == Result::OutOfRange, "MM has no accent amount");

			// Slide and swing are trig blocks 0x1b0 and 0x1e0: a 64-bit word per track.
			require(bridge.setFlag(mem, p, 2, 5, md::RamFlag::Slide, true) == Result::Ok, "MM slide");
			require(bridge.setFlag(mem, p, 2, 5, md::RamFlag::Slide, true) == Result::NoChange, "MM slide again");
			require(mem.read8(base + 0x1b0 + 16 + 7) == 0x20, "MM slide block");
			require(bridge.setFlag(mem, p, 5, 63, md::RamFlag::Swing, true) == Result::Ok, "MM swing");
			require(mem.read8(base + 0x1e0 + 40) == 0x80, "MM swing block");
			require(bridge.setFlag(mem, p, 6, 0, md::RamFlag::Swing, true) == Result::OutOfRange, "MM track 7");

			require(bridge.setSwing(mem, p, 65) == Result::Ok && get32(mem, base + 0x270) == 15, "MM swing amount");
			require(bridge.setSwing(mem, p, 81) == Result::OutOfRange, "MM swing 81%");
			require(bridge.setTempoMultiplier(mem, p, 1) == Result::Ok && mem.read8(base + 0x425) == 1,
				"MM double tempo");
			require(bridge.setTempoMultiplier(mem, p, 2) == Result::OutOfRange, "MM tempo multiplier 2");

			// An off trig on step 9 of track 4, block 0x090. A step's note can be changed only where it has one.
			require(bridge.setMmTrig(mem, p, 3, 8, md::RamMmTrig::Off, true) == Result::Ok, "MM off trig");
			require(mem.read8(base + 0x090 + 24 + 6) == 0x01, "MM off block");
			require(bridge.setMmTrig(mem, p, 3, 8, md::RamMmTrig::Count, true) == Result::OutOfRange, "MM block 13");
			require(bridge.setNote(mem, p, 3, 8, 0x40) == Result::NoChange, "MM note on a step without one");
			require(bridge.setTrig(mem, p, 3, 8, true, 0x30) == Result::Ok, "MM trig");
			require(bridge.setNote(mem, p, 3, 8, 0x40) == Result::Ok && mem.read8(base + l.notes + 3 * 64 + 8) == 0x40,
				"MM note");
			require(bridge.setNote(mem, p, 3, 8, 128) == Result::OutOfRange, "MM note 128");
			// A trigless trig, the note trig alone, and filter alone take a note too; nothing else changes.
			require(bridge.setMmTrig(mem, p, 3, 10, md::RamMmTrig::Note, true) == Result::Ok
				&& bridge.setMmTrig(mem, p, 3, 12, md::RamMmTrig::Filter, true) == Result::Ok, "MM trigless and filter");
			const auto triglessBefore = bridge.readPatternBytes(mem, p);
			require(bridge.setNote(mem, p, 3, 10, 0x30) == Result::Ok && bridge.setNote(mem, p, 3, 12, 0x31) == Result::Ok,
				"MM note on trigless and filter trigs");
			const auto triglessAfter = bridge.readPatternBytes(mem, p);
			int changed = 0;
			for(size_t i = 0; i < triglessBefore.size(); ++i)
				changed += triglessBefore[i] != triglessAfter[i] ? 1 : 0;
			require(changed == 2 && mem.read8(base + l.notes + 3 * 64 + 10) == 0x30
				&& mem.read8(base + l.notes + 3 * 64 + 12) == 0x31, "only the two notes change");
			require(bridge.setMmTrig(mem, p, 3, 10, md::RamMmTrig::Note, false) == Result::Ok
				&& bridge.setMmTrig(mem, p, 3, 12, md::RamMmTrig::Filter, false) == Result::Ok
				&& bridge.setNote(mem, p, 3, 10, 0xff) == Result::OutOfRange, "MM trigless and filter cleared");
			mem.write8(base + l.notes + 3 * 64 + 10, 0xff);
			mem.write8(base + l.notes + 3 * 64 + 12, 0xff);

			bridge.readPattern(mem, p, view);
			require(view.flags[1][2] == bits({5}) && view.flags[2][5] == bits({63}), "MM flags read back");
			require(md::effectiveFlags(view, md::RamFlag::Slide, 2) == bits({5}), "MM effective slide");
			require(view.mmTrigs[static_cast<size_t>(md::RamMmTrig::Slide)][2] == bits({5})
				&& view.mmTrigs[static_cast<size_t>(md::RamMmTrig::Off)][3] == bits({8})
				&& view.mmTrigs[static_cast<size_t>(md::RamMmTrig::Note)][3] == bits({8}), "MM trig blocks read back");
			require(view.swing == 65 && view.tempoMultiplier == 1 && view.notes[3][8] == 0x40, "MM fields read back");
			require(bridge.readPatternBytes(mem, p).size() == l.patternBytes, "MM pattern bytes");
		}
		else
		{
			require(bridge.setMmTrig(mem, p, 0, 0, md::RamMmTrig::Off, true) == Result::OutOfRange,
				"MD has no MM blocks");
			require(bridge.setNote(mem, p, 0, 0, 0x30) == Result::OutOfRange, "MD has no notes");

			// Each track's own: after three switches, 16 words of accent, of slide and of swing, steps 1-32; steps
			// 33-64 in the second record.
			const auto ext = l.extBase + p * l.extStride;
			const auto own = l.trackFlags + p * l.trackFlagsStride;
			require(bridge.setFlag(mem, p, 3, 0, md::RamFlag::Accent, true) == Result::Ok, "MD accent");
			require(mem.read8(own + 0x0c + 3 * 4 + 3) == 0x01, "MD accent word");
			require(bridge.setFlag(mem, p, 2, 40, md::RamFlag::Slide, true) == Result::Ok, "MD slide step 41");
			require(mem.read8(ext + 0x84c + (16 + 2) * 4 + 2) == 0x01, "MD slide step 41 in the second record");
			require(bridge.setFlag(mem, p, 15, 31, md::RamFlag::Swing, true) == Result::Ok, "MD swing step 32");
			require(mem.read8(own + 0x0c + (32 + 15) * 4) == 0x80, "MD swing word");
			require(bridge.setFlag(mem, p, 16, 0, md::RamFlag::Accent, true) == Result::OutOfRange, "MD track 17");

			// The pattern-wide masks: at +0x80 in the first record, +0x40 in the second.
			require(bridge.setFlag(mem, p, all, 1, md::RamFlag::Accent, true) == Result::Ok, "MD accent all step 2");
			require(mem.read8(base + 0x80 + 3) == 0x02, "MD accent all");
			require(bridge.setFlag(mem, p, all, 32, md::RamFlag::Swing, true) == Result::Ok, "MD swing all step 33");
			require(mem.read8(ext + 0x48 + 3) == 0x01, "MD swing all in the second record");

			// With its switch on, a track plays the pattern-wide mask.
			require(bridge.setFlagAll(mem, p, md::RamFlag::Accent, true) == Result::Ok && get32(mem, own) == 1,
				"MD accent all on");
			require(bridge.setFlagAll(mem, p, md::RamFlag::Accent, true) == Result::NoChange, "MD accent all on again");
			bridge.readPattern(mem, p, view);
			require(view.flagsAllOn == 1, "MD switches read back");
			require(view.flags[0][3] == bits({0}) && view.flags[1][2] == bits({40}) && view.flags[2][15] == bits({31}),
				"MD own masks read back");
			require(view.flagsAll[0] == bits({1}) && view.flagsAll[2] == bits({32}), "MD pattern-wide masks read back");
			require(md::effectiveFlags(view, md::RamFlag::Accent, 3) == bits({1}),
				"MD accent plays the pattern-wide mask");
			require(md::effectiveFlags(view, md::RamFlag::Slide, 2) == bits({40}), "MD slide plays the track's own");
			require(bridge.setFlagAll(mem, p, md::RamFlag::Accent, false) == Result::Ok && get32(mem, own) == 0,
				"MD accent all off");

			require(bridge.setAccentAmount(mem, p, 127) == Result::Ok && mem.read8(base + 0x90) == 127,
				"MD accent amount");
			require(bridge.setAccentAmount(mem, p, 128) == Result::OutOfRange, "MD accent amount 128");
			// Swing as the panel leaves it: 51% 0x148, 52% 0x28f, 80% 0x2666.
			require(bridge.setSwing(mem, p, 51) == Result::Ok && get32(mem, base + 0x8c) == 0x148, "MD swing 51%");
			require(bridge.setSwing(mem, p, 52) == Result::Ok && get32(mem, base + 0x8c) == 0x28f, "MD swing 52%");
			require(bridge.setSwing(mem, p, 80) == Result::Ok && get32(mem, base + 0x8c) == 0x2666, "MD swing 80%");
			require(bridge.setSwing(mem, p, 81) == Result::OutOfRange
				&& bridge.setSwing(mem, p, 49) == Result::OutOfRange,
				"MD swing range");
			const uint8_t levels[] = {0, 8, 17, 25, 34, 42, 51, 59, 68, 76, 85, 93, 102, 110, 119, 127};
			for(int level = 0; level < 16; ++level)
				require(md::RamBridge::mdAccentValue(level) == levels[level],
					"MD accent level " + std::to_string(level));
			for(int percent = 50; percent <= 80; ++percent)
				require(md::RamBridge::mdSwingPercent(md::RamBridge::mdSwingRaw(percent)) == percent,
					"MD swing round trip " + std::to_string(percent));
			require(bridge.setTempoMultiplier(mem, p, 3) == Result::Ok && mem.read8(base + 0x92) == 3,
				"MD tempo multiplier");
			require(bridge.setTempoMultiplier(mem, p, 4) == Result::OutOfRange, "MD tempo multiplier 4");
			bridge.readPattern(mem, p, view);
			require(view.swing == 80 && view.accentAmount == 127 && view.tempoMultiplier == 3, "MD amounts read back");

			// The track entry belongs to the pattern's bytes.
			auto bytes = bridge.readPatternBytes(mem, p);
			require(bytes.size() == l.patternBytes + l.extBytes + l.trackFlagsStride, "MD pattern bytes");
			bytes.back() = 0x5a;
			bridge.writePatternBytes(mem, p, bytes);
			require(mem.read8(own + l.trackFlagsStride - 1) == 0x5a, "MD pattern bytes write the track entry");
		}

		// The tempo is global.
		mem.write8(l.tempo, 0x0b);
		mem.write8(l.tempo + 1, 0x40);
		require(bridge.readTempo(mem) == 0x0b40, "tempo");
	}

	// The scale setup. On the MD a page added on the way up is filled from the pages before it while no track has a
	// trig from that page to step 64; the MM only sets the length. Steps 0-based.
	void testScale(const md::MachineModel _model)
	{
		FakeMemory mem;
		md::RamBridge bridge(_model);
		const auto& l = bridge.layout();
		constexpr int p = 11;
		const auto base = l.patternBase + p * l.patternStride;
		md::RamPatternView view;

		if(_model == md::MachineModel::Monomachine)
		{
			initPattern(mem, l, p, 20);
			bridge.readPattern(mem, p, view);
			require(view.scale == 1, "MM length 20 shows scale 32");
			require(bridge.setScale(mem, p, 1) == Result::NoChange, "MM scale unchanged");
			require(bridge.setTrig(mem, p, 0, 0, true) == Result::Ok, "MM trig");
			auto expect = bridge.readPatternBytes(mem, p);
			require(bridge.setScale(mem, p, 2) == Result::Ok, "MM scale 48");
			expect[l.length] = 48;
			require(bridge.readPatternBytes(mem, p) == expect, "MM scale sets only the length");
			require(bridge.setScale(mem, p, 4) == Result::OutOfRange, "MM scale 4");
			return;
		}

		initPattern(mem, l, p, 16);
		require(bridge.setTrig(mem, p, 0, 0, true) == Result::Ok && bridge.setTrig(mem, p, 5, 4, true) == Result::Ok,
			"trigs");
		require(bridge.setFlag(mem, p, 5, 1, md::RamFlag::Accent, true) == Result::Ok, "accent");
		require(bridge.setFlag(mem, p, md::RamEdit::g_allTracks, 2, md::RamFlag::Slide, true) == Result::Ok,
			"slide all");
		require(bridge.setLock(mem, p, 5, 3, 4, 9) == Result::Ok, "lock");
		mem.write8(cellAddr(l, p, 20, 6), 0x42);	// a row not in use
		const auto lockMasks = [&]
		{
			std::vector<uint8_t> masks;
			for(uint32_t i = 0; i < 16 * 4; ++i)
				masks.push_back(mem.read8(base + l.lockMasks + i));
			return masks;
		};
		const auto masks = lockMasks();
		const auto start = bridge.readPatternBytes(mem, p);

		// 16 to 32 steps: steps 1-16 copied to 17-32.
		require(bridge.setScale(mem, p, 1) == Result::Ok, "scale 32");
		require(bridge.setScale(mem, p, 1) == Result::NoChange, "scale 32 again");
		bridge.readPattern(mem, p, view);
		require(view.scale == 1 && view.length == 32, "scale 32 sets the length");
		require(view.trigs[0] == bits({0, 16}) && view.trigs[5] == bits({4, 20}), "scale 32 copies the trigs");
		require(view.flags[0][5] == bits({1, 17}) && view.flagsAll[1] == bits({2, 18}), "scale 32 copies the flags");
		require(view.rowCount == 1 && view.rows[0].values[4] == 9 && view.rows[0].values[20] == 9,
			"scale 32 copies the locks");
		require(mem.read8(cellAddr(l, p, 20, 22)) == 0x42, "scale 32 copies rows not in use");
		require(lockMasks() == masks, "scale 32 leaves the lock masks");
		const auto at32 = bridge.readPatternBytes(mem, p);

		// Down keeps the steps; back up copies nothing while a trig is past step 16.
		require(bridge.setScale(mem, p, 0) == Result::Ok, "scale 16");
		bridge.readPattern(mem, p, view);
		require(view.length == 16 && view.trigs[0] == bits({0, 16}), "scale 16 keeps the steps");
		require(bridge.setTrig(mem, p, 0, 0, false) == Result::Ok, "trig off");
		require(bridge.setScale(mem, p, 1) == Result::Ok, "scale 32 again");
		bridge.readPattern(mem, p, view);
		require(view.trigs[0] == bits({16}), "a trig past the new page blocks the copy");

		// 32 to 48: steps 1-16 to 33-48, and the bits of 49-64 cleared, their lock cells kept.
		require(bridge.setFlag(mem, p, 5, 50, md::RamFlag::Accent, true) == Result::Ok, "accent on step 51");
		mem.write8(cellAddr(l, p, 0, 50), 0x33);
		require(bridge.setScale(mem, p, 2) == Result::Ok, "scale 48");
		bridge.readPattern(mem, p, view);
		require(view.length == 48 && view.scale == 2, "scale 48 sets the length");
		require(view.trigs[0] == bits({16}) && view.trigs[5] == bits({4, 20, 36}), "scale 48 copies the trigs");
		require(view.flags[0][5] == bits({1, 17, 33}) && view.flagsAll[1] == bits({2, 18, 34}),
			"scale 48 copies the flags and clears steps 49-64");
		require(view.rows[0].values[36] == 9 && view.rows[0].values[50] == 0x33, "scale 48 locks");
		require(mem.read8(cellAddr(l, p, 20, 38)) == 0x42, "scale 48 copies rows not in use");

		// 48 to 64: steps 17-32 to 49-64.
		require(bridge.setScale(mem, p, 3) == Result::Ok, "scale 64");
		bridge.readPattern(mem, p, view);
		require(view.length == 64 && view.scale == 3, "scale 64 sets the length");
		require(view.trigs[0] == bits({16, 48}) && view.trigs[5] == bits({4, 20, 36, 52}), "scale 64 copies the trigs");
		require(view.flags[0][5] == bits({1, 17, 33, 49}) && view.flagsAll[1] == bits({2, 18, 34, 50}),
			"scale 64 copies the flags");
		require(view.rows[0].values[52] == 9 && view.rows[0].values[50] == 0xff, "scale 64 copies the lock cells");
		require(mem.read8(cellAddr(l, p, 20, 54)) == 0x42, "scale 64 copies rows not in use");
		require(lockMasks() == masks, "the lock masks stay");

		// A trig on steps 49-64 blocks the copy to 64.
		require(bridge.setScale(mem, p, 2) == Result::Ok, "back to 48");
		require(bridge.setTrig(mem, p, 1, 60, false) == Result::NoChange
			&& bridge.setTrig(mem, p, 1, 60, true) == Result::Ok,
			"trig on step 61");
		const auto blocked = bridge.readPatternBytes(mem, p);
		require(bridge.setScale(mem, p, 3) == Result::Ok, "scale 64 blocked");
		auto expect = blocked;
		expect[l.scale] = 3;
		expect[l.length] = 64;
		require(bridge.readPatternBytes(mem, p) == expect, "a trig on steps 49-64 blocks the copy");

		// Straight from 16 to 64 is the same as one page at a time.
		bridge.writePatternBytes(mem, p, start);
		require(bridge.setScale(mem, p, 3) == Result::Ok, "16 to 64");
		const auto direct = bridge.readPatternBytes(mem, p);
		bridge.writePatternBytes(mem, p, start);
		for(int s = 1; s <= 3; ++s)
			require(bridge.setScale(mem, p, s) == Result::Ok, "page by page " + std::to_string(s));
		require(bridge.readPatternBytes(mem, p) == direct, "16 to 64 at once and page by page");
		bridge.writePatternBytes(mem, p, start);
		require(bridge.setScale(mem, p, 1) == Result::Ok && bridge.readPatternBytes(mem, p) == at32,
			"16 to 32 repeats");
		require(bridge.setScale(mem, p, 4) == Result::OutOfRange && bridge.setScale(mem, p, -1) == Result::OutOfRange,
			"scale range");
	}

	// Each new edit kind reaches its function through apply(), the path queued edits take.
	void testFieldEdits(const md::MachineModel _model)
	{
		FakeMemory viaEdits, viaCalls;
		md::RamBridge a(_model), b(_model);
		const auto& l = a.layout();
		const bool mm = _model == md::MachineModel::Monomachine;
		constexpr int p = 2;
		initPattern(viaEdits, l, p, 16);
		initPattern(viaCalls, l, p, 16);
		using Kind = md::RamEdit::Kind;
		const auto edit = [](const Kind _kind, const int _track, const int _step, const int _param, const int _value,
			const bool _on = true)
		{
			md::RamEdit e;
			e.kind = _kind;
			e.pattern = p;
			e.track = static_cast<uint8_t>(_track);
			e.step = static_cast<uint8_t>(_step);
			e.param = static_cast<uint8_t>(_param);
			e.value = static_cast<uint8_t>(_value);
			e.on = _on;
			return e;
		};
		const auto check = [&](const md::RamEdit& _e, const Result _direct, const std::string& _what)
		{
			require(a.apply(viaEdits, _e) == _direct, _what + ": apply() differs from the direct call");
			require(_direct == Result::Ok, _what + ": direct call not Ok");
		};
		const auto slide = static_cast<int>(md::RamFlag::Slide);
		check(edit(Kind::Flag, 1, 3, slide, 0), b.setFlag(viaCalls, p, 1, 3, md::RamFlag::Slide, true), "flag");
		check(edit(Kind::Swing, 0, 0, 0, 62), b.setSwing(viaCalls, p, 62), "swing");
		check(edit(Kind::TempoMultiplier, 0, 0, 0, 1), b.setTempoMultiplier(viaCalls, p, 1), "tempo multiplier");
		check(edit(Kind::Trig, 0, 1, 0, 0), b.setTrig(viaCalls, p, 0, 1, true), "trig");
		check(edit(Kind::Scale, 0, 0, 0, 1), b.setScale(viaCalls, p, 1), "scale");
		require(a.apply(viaEdits, edit(Kind::Flag, 1, 3, 3, 0)) == Result::OutOfRange, "flag 3");
		if(mm)
		{
			check(edit(Kind::MmTrig, 2, 7, static_cast<int>(md::RamMmTrig::Off), 0),
				b.setMmTrig(viaCalls, p, 2, 7, md::RamMmTrig::Off, true), "MM trig block");
			check(edit(Kind::Note, 0, 1, 0, 0x45), b.setNote(viaCalls, p, 0, 1, 0x45), "note");
			require(a.apply(viaEdits, edit(Kind::MmTrig, 2, 7, 13, 0)) == Result::OutOfRange, "MM block 13");
		}
		else
		{
			check(edit(Kind::Flag, md::RamEdit::g_allTracks, 4, 0, 0),
				b.setFlag(viaCalls, p, md::RamEdit::g_allTracks, 4, md::RamFlag::Accent, true), "pattern-wide flag");
			check(edit(Kind::FlagAll, 0, 0, 0, 0, true), b.setFlagAll(viaCalls, p, md::RamFlag::Accent, true),
				"all switch");
			check(edit(Kind::AccentAmount, 0, 0, 0, 90), b.setAccentAmount(viaCalls, p, 90), "accent amount");
		}
		require(a.readPatternBytes(viaEdits, p) == b.readPatternBytes(viaCalls, p), "edits and direct calls differ");
	}

}

namespace
{
	// The working kit is saved over the one it came from, and over no other: only once it has been still, and only while
	// it is still the kit that was asked for.
	void testSaveKit(const md::MachineModel _model)
	{
		FakeMemory mem;
		md::RamBridge bridge(_model);
		const auto& l = bridge.layout();
		const auto working = l.workingKit + l.kitData;
		const auto saved = [&](const int _kit) { return l.savedKits + static_cast<uint32_t>(_kit) * l.kitBytes; };
		const auto load = [&](const int _kit)
		{
			mem.write8(l.kitNumber, static_cast<uint8_t>(_kit));
			for(uint32_t i = 0; i < l.kitBytes; ++i)
				mem.write8(working + i, mem.read8(saved(_kit) + i));
		};
		for(int k = 0; k < l.kits; ++k)
			for(uint32_t i = 0; i < l.kitBytes; ++i)
				mem.write8(saved(k) + i, static_cast<uint8_t>((i * 7 + static_cast<uint32_t>(k) * 13) & 0x7f));
		const auto param = l.workingKit + l.kitParams + 3;
		const auto savedParam = [&](const int _kit) { return mem.read8(saved(_kit) + l.kitParams + 3 - l.kitData); };
		constexpr uint32_t block = 256;
		const auto run = [&](const uint32_t _samples)
		{
			for(uint32_t n = 0; n < _samples; n += block)
				bridge.service(mem, l.firmware, true, block);
		};
		constexpr auto still = md::RamBridge::g_kitStillSamples + 4 * md::RamBridge::g_kitLookSamples;
		md::RamPatternView view;
		const auto unsaved = [&]
		{
			require(bridge.latestPattern(view), "no view");
			return view.kit.unsaved;
		};
		bridge.watchPattern(0);

		load(5);
		run(still);
		require(!unsaved() && view.kit.number == 5 && !bridge.isKitUnsaved(mem), "a kit just loaded has nothing to save");
		mem.write8(l.workingKit + l.kitName, 'Z');
		run(still);
		require(!unsaved(), "a name alone is nothing to save");
		mem.write8(param, 99);
		run(still);
		require(unsaved() && bridge.isKitUnsaved(mem) && savedParam(5) != 99, "a change shows, and waits to be saved");

		// Asked for, all of it is saved, name included, and the kits beside it are left alone.
		const auto before = mem.m_bytes;
		bridge.saveKit(5);
		run(still);
		require(!unsaved() && savedParam(5) == 99 && mem.read8(saved(5) + l.kitName - l.kitData) == 'Z', "kit saved");
		for(size_t i = 0; i < before.size(); ++i)
			require(before[i] == mem.m_bytes[i] || (i >= saved(5) && i < saved(6)), "saving a kit wrote elsewhere");

		// Another kit loaded before it could be saved: neither is touched, then or later.
		mem.write8(param, 98);
		bridge.saveKit(5);
		run(block);
		load(6);
		mem.write8(param, 97);
		run(still);
		const auto six = savedParam(6);
		require(savedParam(5) == 99 && six != 97 && unsaved(), "a save asked for one kit reached another");
		load(5);
		mem.write8(param, 96);
		run(still);
		require(savedParam(5) == 99, "a save out of date was kept");

		// By itself: not while it keeps changing, then once it is still, and with nobody watching a pattern too.
		bridge.setAutoSaveKit(true);
		bridge.watchPattern(md::RamBridge::g_watchNone);
		for(int i = 0; i < 100; ++i)
		{
			mem.write8(param, static_cast<uint8_t>(20 + i % 50));
			run(2 * md::RamBridge::g_kitLookSamples);
			require(savedParam(5) == 99, "saved while still changing");
		}
		mem.write8(param, 42);
		run(still);
		require(savedParam(5) == 42 && savedParam(6) == six, "not saved by itself");
		bridge.setAutoSaveKit(false);
		mem.write8(param, 43);
		run(still);
		require(savedParam(5) == 42, "saved by itself while off");

		// A number past the kits there are, as in a machine starting up: nothing to save it over.
		mem.write8(l.kitNumber, static_cast<uint8_t>(l.kits));
		bridge.setAutoSaveKit(true);
		const auto odd = mem.m_bytes;
		run(still);
		require(mem.m_bytes == odd && !bridge.isKitUnsaved(mem), "a kit with no number saved");
	}
}

int main()
{
	try
	{
		for(const auto model : {md::MachineModel::Machinedrum, md::MachineModel::Monomachine})
		{
			testLockRows(model);
			testLength(model);
			testQueue(model);
			testFields(model);
			testScale(model);
			testFieldEdits(model);
			testSaveKit(model);
		}
		std::cout << "mdRamBridgeTest: PASS\n";
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::cerr << "mdRamBridgeTest: " << _e.what() << '\n';
		return 1;
	}
}
