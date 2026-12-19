// Unit test for md::RamBridge's lock-row bookkeeping, pattern lengths and its cross-thread queue, on a plain byte
// array instead of emulated RAM. mdRamBridgeFirmwareTest checks the same rules against the real firmware.
#include "mdLib/mdrambridge.h"

#include <atomic>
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
		FakeMemory() : m_bytes(0x300000, 0) {}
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
			// One page to three: the second stays empty, the third takes the first's steps.
			require(bridge.setLength(mem, 6, 40) == Result::Ok, "length 40");
			require(mem.read8(base + 0x93) == 2 && mem.read8(base + l.length) == 40, "three pages, length 40");
			md::RamPatternView view;
			bridge.readPattern(mem, 6, view);
			require(view.length == 40 && view.trigs[0] == (1ull | 1ull << 32), "step 1 copied to step 33 only");
			require(view.rowCount == 1 && view.rows[0].values[32] == 33 && view.rows[0].values[16] == 0xff,
				"step 1's lock copied to step 33 only");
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
		viaQueue.service(queued, l.firmware, false);
		require(viaQueue.appliedCount() == 0, "not ready: edits wait");
		viaQueue.service(queued, l.firmware, true);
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
			viaQueue.service(other, l.firmware ^ 1, true);
			require(!viaQueue.isAvailable(), "unavailable on another image");
			require(viaQueue.refusedCount() == refused + 3, "edits refused on another image");
			require(other.m_bytes == before, "another image's memory untouched");
			require(viaQueue.latestPlay().block == block, "nothing published on another image");
			viaQueue.service(queued, l.firmware, true);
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
			viaQueue.service(queued, l.firmware, true);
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
		viaQueue.service(queued, l.firmware, true);
		const auto play = viaQueue.latestPlay();
		require(play.pattern == 7 && play.step == 12 && play.songRow == 3 && play.clock == 200, "play state");
		require(viaQueue.latestPattern(view) && view.pattern == 7, "the playing pattern is published");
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
