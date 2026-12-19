#include "mdrambridge.h"

#include "mdmc.h"

#include <algorithm>

namespace md
{
	namespace
	{
		// Machinedrum UW OS 1.63. A pattern is a 0x896-byte record for steps 1-32 plus a 0x90c-byte record for
		// steps 33-64. Trigs and lock masks are big-endian 32-bit words, one per track. Lock values sit in 64 rows of
		// 32 steps in each record: at +0x96 in the first, at +0x4c in the second. The working kit has the layout of a
		// kit dump, header bytes included: name at +0x0a, 24 parameters per track at +0x1a, 32-bit machine ids at
		// +0x1aa.
		// Accent, slide and swing: the pattern-wide masks at +0x80 (steps 33-64 at +0x40 in the second record), then
		// the swing amount; accent amount, length, tempo multiplier and scale from +0x90. Each track's own masks, and
		// the switches that say whether the pattern-wide ones play instead, are in 0xcc-byte entries at 0x16bdc0, with
		// steps 33-64 at +0x84c in the second record. The sequencer runs at the tempo in internal SRAM; the copy at
		// 0x112170 is the global setting a project saves.
		const RamBridgeLayout g_machinedrum{
			MachineModel::Machinedrum, g_mdOs163Fingerprint, 16, 64, 64, 24, 128, 256,
			0x1272c0, 0x896, 0x896,
			0x180000, 0x90c, 0x90c,
			0x40, 0, 0x91,
			0,
			0x1126ae, 10,
			0x28d205, 0, 0x261aa7, 0x2b18f5, 0x284c61,
			0x100000, 0x0a, 16,
			0x1a, 24, 24,
			0x1aa, 4,
			0x28b34a, 0,
			0x80, 0x40,
			0x16bdc0, 0xcc, 0x84c,
			0x8c, 0x90, 0x92, 0x93,
			0x100150e};

		// Monomachine OS 1.32b. A pattern is one 0x1978-byte record, identical to its decoded SysEx dump. Trigs are
		// 13 blocks of six big-endian 64-bit words; lock masks are 8 bytes per track with parameter p at bit (p & 7)
		// of byte (p >> 3); lock values are 62 rows of 64 steps at +0x557, with a row count at +0x556. The working kit
		// is its decoded dump too: 72 parameters per track at +0x11, numbered as locks are, and machine ids at +0x1c1.
		// Slide and swing are trig blocks; the swing amount (percent - 50) is at +0x270 and double tempo at +0x425. The
		// sequencer runs at the tempo in main RAM; a SysEx tempo change leaves the stored copy at 0x100002 behind.
		const RamBridgeLayout g_monomachine{
			MachineModel::Monomachine, g_mmOs132bFingerprint, 6, 64, 62, 64, 128, 200,
			0x116ae4, 0x1978, 0x1978,
			0, 0, 0,
			0x274, 0x556, 0x424,
			0x2a4,
			0x1e26e8, 24,
			0x2bda2d, 0x2bda35, 0x257e57, 0x26b93b, 0x2bdf3d,
			0x100028, 0, 11,
			0x11, 72, 64,
			0x1c1, 1,
			0x1fff3f, 4,
			0, 0,
			0, 0, 0,
			0x270, 0, 0x425, 0,
			0x2bda84};

		// MD pages. A record's +0x93 is its scale, the pages of 16 steps the pattern holds, less one. Steps take bits
		// of big-endian 32-bit words, steps 1-32 in one word and 33-64 in another: each track's trigs; the pattern's
		// accent, slide and swing words, at +0x80 in the first record and +0x40 in the second; and each track's own
		// accent, slide and swing, 16 words each, for steps 1-32 in an array of 0xcc-byte entries at 0x16bdc0 (from
		// +0x0c) and for steps 33-64 at +0x84c in the second record.
		constexpr uint32_t g_mdScale = 0x93;
		constexpr uint32_t g_mdPatternWords = 0x80;
		constexpr uint32_t g_mdExtPatternWords = 0x40;
		constexpr uint32_t g_mdTrackWords = 0x16bdc0 + 0x0c;
		constexpr uint32_t g_mdTrackWordsStride = 0xcc;
		constexpr uint32_t g_mdExtTrackWords = 0x84c;

		// The MM plays the length of the pattern it has loaded from three copies of it, which its scale setup sets with
		// the record's.
		constexpr uint32_t g_mmLiveLengths[] = {0x2bda39, 0x2bda41, 0x2bda49};

		// A trig placed from the MM panel sets the amp, filter and LFO trigs and the block at +0x120.
		constexpr uint32_t g_mmTrigBlocks[] = {0x000, 0x030, 0x060, 0x120};
		constexpr uint8_t g_unlocked = 0xff;

		constexpr uint32_t g_mmTrigBlockBytes = 0x30;	// six 64-bit masks
		constexpr uint32_t g_mdTrackFlagWords = 0x0c;	// past the three "all" switches
		constexpr int g_maxScale = 3;

		uint32_t get32(RamBridgeMemory& _mem, const uint32_t _addr)
		{
			uint32_t value = 0;
			for(uint32_t i = 0; i < 4; ++i)
				value = value << 8 | _mem.read8(_addr + i);
			return value;
		}

		bool put32(RamBridgeMemory& _mem, const uint32_t _addr, const uint32_t _value)
		{
			if(get32(_mem, _addr) == _value)
				return false;
			for(uint32_t i = 0; i < 4; ++i)
				_mem.write8(_addr + i, static_cast<uint8_t>(_value >> (24 - 8 * i)));
			return true;
		}

		bool put8(RamBridgeMemory& _mem, const uint32_t _addr, const uint8_t _value)
		{
			if(_mem.read8(_addr) == _value)
				return false;
			_mem.write8(_addr, _value);
			return true;
		}

		RamEditResult result(const bool _changed)
		{
			return _changed ? RamEditResult::Ok : RamEditResult::NoChange;
		}
	}

	uint8_t MicrocontrollerRamBridgeMemory::read8(const uint32_t _addr)
	{
		return m_uc.read8(_addr);
	}

	void MicrocontrollerRamBridgeMemory::write8(const uint32_t _addr, const uint8_t _value)
	{
		m_uc.write8(_addr, _value);
	}

	RamBridge::RamBridge(const MachineModel _model) : m_layout(layoutFor(_model))
	{
	}

	const RamBridgeLayout& RamBridge::layoutFor(const MachineModel _model)
	{
		return _model == MachineModel::Monomachine ? g_monomachine : g_machinedrum;
	}

	bool RamBridge::valid(const int _pattern, const int _track, const int _step) const
	{
		return _pattern >= 0 && _pattern < m_layout.patterns
			&& _track >= 0 && _track < m_layout.tracks
			&& _step >= 0 && _step < m_layout.steps;
	}

	uint32_t RamBridge::record(const int _pattern) const
	{
		return m_layout.patternBase + static_cast<uint32_t>(_pattern) * m_layout.patternStride;
	}

	uint32_t RamBridge::ext(const int _pattern) const
	{
		return m_layout.extBase + static_cast<uint32_t>(_pattern) * m_layout.extStride;
	}

	uint32_t RamBridge::cell(const int _pattern, const int _row, const int _step) const
	{
		const auto row = static_cast<uint32_t>(_row);
		if(m_layout.model == MachineModel::Machinedrum)
		{
			return _step < 32
				? record(_pattern) + 0x96 + row * 32 + static_cast<uint32_t>(_step)
				: ext(_pattern) + 0x4c + row * 32 + static_cast<uint32_t>(_step - 32);
		}
		return record(_pattern) + 0x557 + row * 64 + static_cast<uint32_t>(_step);
	}

	uint32_t RamBridge::maskAddr(const int _pattern, const int _track, const int _param, uint8_t& _bit) const
	{
		_bit = static_cast<uint8_t>(1u << (_param & 7));
		const auto base = record(_pattern) + m_layout.lockMasks;
		if(m_layout.model == MachineModel::Machinedrum)
			return base + static_cast<uint32_t>(_track) * 4 + static_cast<uint32_t>(3 - _param / 8);
		return base + static_cast<uint32_t>(_track) * 8 + static_cast<uint32_t>(_param / 8);
	}

	bool RamBridge::maskBit(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _param) const
	{
		uint8_t bit;
		const auto addr = maskAddr(_pattern, _track, _param, bit);
		return (_mem.read8(addr) & bit) != 0;
	}

	void RamBridge::setMaskBit(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _param, const bool _on)
	{
		uint8_t bit;
		const auto addr = maskAddr(_pattern, _track, _param, bit);
		const auto value = _mem.read8(addr);
		_mem.write8(addr, _on ? static_cast<uint8_t>(value | bit) : static_cast<uint8_t>(value & ~bit));
	}

	// The row a (track, parameter) lock has, or would get: the number of mask bits set before it, reading tracks in
	// order and parameters in order within each.
	int RamBridge::rank(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _param) const
	{
		int row = 0;
		for(int t = 0; t <= _track; ++t)
		{
			const int end = t == _track ? _param : m_layout.lockParams;
			for(int p = 0; p < end; ++p)
				row += maskBit(_mem, _pattern, t, p) ? 1 : 0;
		}
		return row;
	}

	int RamBridge::rowsUsed(RamBridgeMemory& _mem, const int _pattern) const
	{
		return rank(_mem, _pattern, m_layout.tracks - 1, m_layout.lockParams);
	}

	void RamBridge::moveRow(RamBridgeMemory& _mem, const int _pattern, const int _from, const int _to)
	{
		for(int s = 0; s < m_layout.steps; ++s)
			_mem.write8(cell(_pattern, _to, s), _mem.read8(cell(_pattern, _from, s)));
	}

	void RamBridge::fillRow(RamBridgeMemory& _mem, const int _pattern, const int _row, const uint8_t _value)
	{
		for(int s = 0; s < m_layout.steps; ++s)
			_mem.write8(cell(_pattern, _row, s), _value);
	}

	// Only steps inside the pattern's length count: rows the factory patterns made for 32 steps hold zeros past it.
	bool RamBridge::rowEmpty(RamBridgeMemory& _mem, const int _pattern, const int _row) const
	{
		int length = _mem.read8(record(_pattern) + m_layout.length);
		if(length < 1 || length > m_layout.steps)
			length = m_layout.steps;
		for(int s = 0; s < length; ++s)
		{
			if(_mem.read8(cell(_pattern, _row, s)) != g_unlocked)
				return false;
		}
		return true;
	}

	void RamBridge::addToLockCount(RamBridgeMemory& _mem, const int _pattern, const int _delta)
	{
		if(!m_layout.locksUsed)
			return;
		const auto addr = record(_pattern) + m_layout.locksUsed;
		_mem.write8(addr, static_cast<uint8_t>(_mem.read8(addr) + _delta));
	}

	// As the firmware does it: later rows move up one and the last row is filled with 0xff.
	void RamBridge::removeRow(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _param)
	{
		const int row = rank(_mem, _pattern, _track, _param);
		for(int r = row; r < m_layout.lockRows - 1; ++r)
			moveRow(_mem, _pattern, r + 1, r);
		fillRow(_mem, _pattern, m_layout.lockRows - 1, g_unlocked);
		setMaskBit(_mem, _pattern, _track, _param, false);
		addToLockCount(_mem, _pattern, -1);
	}

	RamPlayState RamBridge::readPlay(RamBridgeMemory& _mem) const
	{
		RamPlayState state;
		state.pattern = _mem.read8(m_layout.livePattern);
		state.nextPattern = m_layout.liveNextPattern ? static_cast<int16_t>(_mem.read8(m_layout.liveNextPattern)) : int16_t{-1};
		state.step = _mem.read8(m_layout.liveStep);
		state.songRow = _mem.read8(m_layout.liveSongRow);
		state.clock = _mem.read8(m_layout.liveClock);
		state.block = m_block.load(std::memory_order_relaxed);
		return state;
	}

	void RamBridge::readPattern(RamBridgeMemory& _mem, const int _pattern, RamPatternView& _out) const
	{
		_out.pattern = _pattern;
		_out.rowCount = 0;
		_out.length = 0;
		_out.trigs.fill(0);
		for(auto& notes : _out.notes)
			notes.fill(0xff);
		readFields(_mem, _pattern, _out);
		if(_pattern < 0 || _pattern >= m_layout.patterns)
			return;

		const auto base = record(_pattern);
		_out.length = _mem.read8(base + m_layout.length);
		for(int t = 0; t < m_layout.tracks; ++t)
		{
			uint64_t word = 0;
			if(m_layout.model == MachineModel::Machinedrum)
			{
				uint64_t high = 0;
				for(uint32_t i = 0; i < 4; ++i)
				{
					word = (word << 8) | _mem.read8(base + static_cast<uint32_t>(t) * 4 + i);
					high = (high << 8) | _mem.read8(ext(_pattern) + static_cast<uint32_t>(t) * 4 + i);
				}
				word |= high << 32;
			}
			else
			{
				for(uint32_t i = 0; i < 8; ++i)
					word = (word << 8) | _mem.read8(base + static_cast<uint32_t>(t) * 8 + i);
			}
			_out.trigs[static_cast<size_t>(t)] = word;
		}

		for(size_t t = 0; t < _out.notes.size(); ++t)
			for(size_t s = 0; s < 64; ++s)
				_out.notes[t][s] = m_layout.notes && t < static_cast<size_t>(m_layout.tracks)
					? _mem.read8(base + m_layout.notes + static_cast<uint32_t>(t * 64 + s)) : uint8_t{0xff};

		for(int t = 0; t < m_layout.tracks; ++t)
		{
			for(int p = 0; p < m_layout.lockParams; ++p)
			{
				if(_out.rowCount >= m_layout.lockRows || !maskBit(_mem, _pattern, t, p))
					continue;
				auto& row = _out.rows[static_cast<size_t>(_out.rowCount)];
				row.track = static_cast<uint8_t>(t);
				row.param = static_cast<uint8_t>(p);
				for(int s = 0; s < m_layout.steps; ++s)
					row.values[static_cast<size_t>(s)] = _mem.read8(cell(_pattern, _out.rowCount, s));
				++_out.rowCount;
			}
		}
	}

	RamEditResult RamBridge::setTrig(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _step,
		const bool _on, const uint8_t _note)
	{
		if(!valid(_pattern, _track, _step))
			return RamEditResult::OutOfRange;

		bool changed = false;
		const auto flip = [&](const uint32_t _addr, const uint8_t _bit)
		{
			const auto value = _mem.read8(_addr);
			const auto next = _on ? static_cast<uint8_t>(value | _bit) : static_cast<uint8_t>(value & ~_bit);
			if(next != value)
			{
				_mem.write8(_addr, next);
				changed = true;
			}
		};

		const auto bit = static_cast<uint8_t>(1u << (_step & 7));
		const auto track = static_cast<uint32_t>(_track);
		if(m_layout.model == MachineModel::Machinedrum)
		{
			flip(_step < 32
				? record(_pattern) + track * 4 + static_cast<uint32_t>(3 - _step / 8)
				: ext(_pattern) + track * 4 + static_cast<uint32_t>(3 - (_step - 32) / 8), bit);
		}
		else
		{
			for(const auto block : g_mmTrigBlocks)
				flip(record(_pattern) + block + track * 8 + static_cast<uint32_t>(7 - _step / 8), bit);
			const auto noteAddr = record(_pattern) + m_layout.notes + track * 64 + static_cast<uint32_t>(_step);
			const auto note = _on ? _note : g_unlocked;
			if(_mem.read8(noteAddr) != note)
			{
				_mem.write8(noteAddr, note);
				changed = true;
			}
		}

		if(!_on)
		{
			// The firmware deletes a trig's locks with it, and removes a row once nothing in it is locked. Walk the
			// track's parameters from the last so a removed row never shifts one still to be visited.
			for(int p = m_layout.lockParams - 1; p >= 0; --p)
			{
				if(!maskBit(_mem, _pattern, _track, p))
					continue;
				const int row = rank(_mem, _pattern, _track, p);
				if(_mem.read8(cell(_pattern, row, _step)) == g_unlocked)
					continue;
				_mem.write8(cell(_pattern, row, _step), g_unlocked);
				changed = true;
				if(rowEmpty(_mem, _pattern, row))
					removeRow(_mem, _pattern, _track, p);
			}
		}
		return changed ? RamEditResult::Ok : RamEditResult::NoChange;
	}

	RamEditResult RamBridge::setLock(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _param,
		const int _step, const uint8_t _value)
	{
		if(!valid(_pattern, _track, _step) || _param < 0 || _param >= m_layout.lockParams || _value > 127)
			return RamEditResult::OutOfRange;

		const int row = rank(_mem, _pattern, _track, _param);
		if(!maskBit(_mem, _pattern, _track, _param))
		{
			if(rowsUsed(_mem, _pattern) >= m_layout.lockRows)
				return RamEditResult::NoFreeRow;
			for(int r = m_layout.lockRows - 2; r >= row; --r)
				moveRow(_mem, _pattern, r, r + 1);
			fillRow(_mem, _pattern, row, g_unlocked);
			setMaskBit(_mem, _pattern, _track, _param, true);
			addToLockCount(_mem, _pattern, 1);
		}
		else if(_mem.read8(cell(_pattern, row, _step)) == _value)
		{
			return RamEditResult::NoChange;
		}
		_mem.write8(cell(_pattern, row, _step), _value);
		return RamEditResult::Ok;
	}

	RamEditResult RamBridge::clearLock(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _param,
		const int _step)
	{
		if(!valid(_pattern, _track, _step) || _param < 0 || _param >= m_layout.lockParams)
			return RamEditResult::OutOfRange;
		if(!maskBit(_mem, _pattern, _track, _param))
			return RamEditResult::NoChange;

		const int row = rank(_mem, _pattern, _track, _param);
		if(_mem.read8(cell(_pattern, row, _step)) == g_unlocked)
			return RamEditResult::NoChange;
		_mem.write8(cell(_pattern, row, _step), g_unlocked);
		if(rowEmpty(_mem, _pattern, row))
			removeRow(_mem, _pattern, _track, _param);
		return RamEditResult::Ok;
	}

	RamEditResult RamBridge::setSongRowPattern(RamBridgeMemory& _mem, const int _row, const uint8_t _pattern)
	{
		if(_row < 0 || _row >= m_layout.songRows || _pattern >= m_layout.patterns)
			return RamEditResult::OutOfRange;
		// The sequencer plays the working song, not the stored slot.
		const auto addr = m_layout.workingSong + 16 + static_cast<uint32_t>(_row) * m_layout.songRowBytes;
		if(_mem.read8(addr) == _pattern)
			return RamEditResult::NoChange;
		_mem.write8(addr, _pattern);
		return RamEditResult::Ok;
	}

	// The byte and bit of an MD step in a pair of big-endian 32-bit words, steps 1-32 at _low and 33-64 at _high.
	uint32_t RamBridge::stepBit(const uint32_t _low, const uint32_t _high, const int _step, uint8_t& _bit)
	{
		_bit = static_cast<uint8_t>(1u << (_step & 7));
		if(_step < 32)
			return _low + static_cast<uint32_t>(3 - _step / 8);
		return _high + static_cast<uint32_t>(3 - (_step - 32) / 8);
	}

	// Calls _f(low, high) for each pair of an MD pattern's words, steps 1-32 and 33-64: its tracks' trigs if _trigs,
	// and the accent, slide and swing words, the pattern's and each track's.
	template<typename F> void RamBridge::forEachWord(const int _pattern, const bool _trigs, F&& _f) const
	{
		if(_trigs)
			for(uint32_t t = 0; t < 16; ++t)
				_f(record(_pattern) + t * 4, ext(_pattern) + t * 4);
		for(uint32_t w = 0; w < 3; ++w)
			_f(record(_pattern) + g_mdPatternWords + w * 4, ext(_pattern) + g_mdExtPatternWords + w * 4);
		const auto trackWords = g_mdTrackWords + static_cast<uint32_t>(_pattern) * g_mdTrackWordsStride;
		for(uint32_t w = 0; w < 3 * 16; ++w)
			_f(trackWords + w * 4, ext(_pattern) + g_mdExtTrackWords + w * 4);
	}

	// One step's every byte and bit, on the MD: trigs, locks in every row, and the accent, slide and swing bits.
	void RamBridge::copyStep(RamBridgeMemory& _mem, const int _pattern, const int _from, const int _to)
	{
		forEachWord(_pattern, true, [&](const uint32_t _low, const uint32_t _high)
		{
			uint8_t from, to;
			const auto src = stepBit(_low, _high, _from, from);
			const auto dst = stepBit(_low, _high, _to, to);
			const auto value = _mem.read8(dst);
			const auto on = (_mem.read8(src) & from) != 0;
			_mem.write8(dst, on ? static_cast<uint8_t>(value | to) : static_cast<uint8_t>(value & ~to));
		});
		for(int r = 0; r < m_layout.lockRows; ++r)
			_mem.write8(cell(_pattern, r, _to), _mem.read8(cell(_pattern, r, _from)));
	}

	// The MD's scale setup, one page up, and the length becomes the scale's. The second page keeps what the first
	// record holds. A page in the second record takes the steps 32 before it, but only when no track has a trig from
	// it to step 64; otherwise it keeps what it holds too. Filling the third page clears the fourth's accent, slide
	// and swing bits, though not its locks.
	void RamBridge::addPage(RamBridgeMemory& _mem, const int _pattern)
	{
		const auto scale = std::min<int>(_mem.read8(record(_pattern) + g_mdScale), 3);
		if(scale >= 3)
			return;
		const auto first = (scale + 1) * 16;
		auto empty = first >= 32;
		for(int t = 0; t < 16 && empty; ++t)
		{
			uint32_t word = 0;
			for(uint32_t i = 0; i < 4; ++i)
				word = word << 8 | _mem.read8(ext(_pattern) + static_cast<uint32_t>(t) * 4 + i);
			empty = (word >> (first - 32)) == 0;
		}
		for(int s = first; empty && s < first + 16; ++s)
			copyStep(_mem, _pattern, s - 32, s);
		for(int s = first + 16; empty && s < 64; ++s)
		{
			forEachWord(_pattern, false, [&](const uint32_t _low, const uint32_t _high)
			{
				uint8_t bit;
				const auto addr = stepBit(_low, _high, s, bit);
				_mem.write8(addr, static_cast<uint8_t>(_mem.read8(addr) & ~bit));
			});
		}
		_mem.write8(record(_pattern) + g_mdScale, static_cast<uint8_t>(scale + 1));
		_mem.write8(record(_pattern) + m_layout.length, static_cast<uint8_t>(first + 16));
	}

	RamEditResult RamBridge::setLength(RamBridgeMemory& _mem, const int _pattern, const int _length)
	{
		if(_pattern < 0 || _pattern >= m_layout.patterns || _length < g_minLength || _length > m_layout.steps)
			return RamEditResult::OutOfRange;
		const auto addr = record(_pattern) + m_layout.length;
		auto changed = false;
		if(m_layout.model == MachineModel::Machinedrum)
		{
			while(_length > (std::min<int>(_mem.read8(record(_pattern) + g_mdScale), 3) + 1) * 16)
			{
				addPage(_mem, _pattern);
				changed = true;
			}
		}
		if(_mem.read8(addr) != _length)
		{
			_mem.write8(addr, static_cast<uint8_t>(_length));
			changed = true;
		}
		if(m_layout.model == MachineModel::Monomachine && _mem.read8(m_layout.livePattern) == _pattern)
		{
			for(const auto live : g_mmLiveLengths)
			{
				changed |= _mem.read8(live) != _length;
				_mem.write8(live, static_cast<uint8_t>(_length));
			}
		}
		return changed ? RamEditResult::Ok : RamEditResult::NoChange;
	}

	RamEditResult RamBridge::apply(RamBridgeMemory& _mem, const RamEdit& _edit)
	{
		switch(_edit.kind)
		{
		case RamEdit::Kind::Trig:
			return setTrig(_mem, _edit.pattern, _edit.track, _edit.step, _edit.on, _edit.note);
		case RamEdit::Kind::Lock:
			return setLock(_mem, _edit.pattern, _edit.track, _edit.param, _edit.step, _edit.value);
		case RamEdit::Kind::Unlock:
			return clearLock(_mem, _edit.pattern, _edit.track, _edit.param, _edit.step);
		case RamEdit::Kind::SongPattern:
			return setSongRowPattern(_mem, _edit.row, _edit.pattern);
		case RamEdit::Kind::Length:
			return setLength(_mem, _edit.pattern, _edit.value);
		case RamEdit::Kind::Flag:
			return setFlag(_mem, _edit.pattern, _edit.track, _edit.step, static_cast<RamFlag>(_edit.param), _edit.on);
		case RamEdit::Kind::FlagAll:
			return setFlagAll(_mem, _edit.pattern, static_cast<RamFlag>(_edit.param), _edit.on);
		case RamEdit::Kind::AccentAmount:
			return setAccentAmount(_mem, _edit.pattern, _edit.value);
		case RamEdit::Kind::Swing:
			return setSwing(_mem, _edit.pattern, _edit.value);
		case RamEdit::Kind::TempoMultiplier:
			return setTempoMultiplier(_mem, _edit.pattern, _edit.value);
		case RamEdit::Kind::Scale:
			return setScale(_mem, _edit.pattern, _edit.value);
		case RamEdit::Kind::MmTrig:
			return setMmTrig(_mem, _edit.pattern, _edit.track, _edit.step, static_cast<RamMmTrig>(_edit.param),
				_edit.on);
		case RamEdit::Kind::Note:
			return setNote(_mem, _edit.pattern, _edit.track, _edit.step, _edit.value);
		}
		return RamEditResult::OutOfRange;
	}

	uint32_t RamBridge::trackFlags(const int _pattern) const
	{
		return m_layout.trackFlags + static_cast<uint32_t>(_pattern) * m_layout.trackFlagsStride;
	}

	uint32_t RamBridge::mmBlock(const int _pattern, const RamMmTrig _block, const int _track) const
	{
		return record(_pattern) + static_cast<uint32_t>(_block) * g_mmTrigBlockBytes
			+ static_cast<uint32_t>(_track) * 8;
	}

	// A step mask, bit s = step s + 1, big-endian: steps 1-32 at _low and 33-64 at _high as the MD keeps them, or with
	// _high zero one 64-bit word at _low, as the MM keeps them.
	uint64_t RamBridge::read64(RamBridgeMemory& _mem, const uint32_t _low, const uint32_t _high)
	{
		if(!_high)
			return uint64_t{get32(_mem, _low)} << 32 | get32(_mem, _low + 4);
		return uint64_t{get32(_mem, _high)} << 32 | get32(_mem, _low);
	}

	// True if a byte changed.
	bool RamBridge::write64(RamBridgeMemory& _mem, const uint32_t _low, const uint32_t _high, const uint64_t _value)
	{
		const auto high = static_cast<uint32_t>(_value >> 32);
		const auto low = static_cast<uint32_t>(_value);
		if(!_high)
		{
			const bool a = put32(_mem, _low, high);
			const bool b = put32(_mem, _low + 4, low);
			return a || b;
		}
		const bool a = put32(_mem, _low, low);
		const bool b = put32(_mem, _high, high);
		return a || b;
	}

	bool RamBridge::setBit(RamBridgeMemory& _mem, const uint32_t _low, const uint32_t _high, const int _step,
		const bool _on)
	{
		const auto value = read64(_mem, _low, _high);
		const auto bit = uint64_t{1} << _step;
		return write64(_mem, _low, _high, _on ? value | bit : value & ~bit);
	}

	// Calls _f(low, high) for every MD mask with a bit per step: the tracks' trigs, the pattern-wide accent, slide and
	// swing, and each track's own.
	template<typename F> void RamBridge::forEachStepWord(const int _pattern, F&& _f) const
	{
		for(uint32_t t = 0; t < 16; ++t)
			_f(record(_pattern) + t * 4, ext(_pattern) + t * 4);
		for(uint32_t f = 0; f < 3; ++f)
			_f(record(_pattern) + m_layout.flagsAll + f * 4, ext(_pattern) + m_layout.extFlagsAll + f * 4);
		for(uint32_t w = 0; w < 3 * 16; ++w)
			_f(trackFlags(_pattern) + g_mdTrackFlagWords + w * 4, ext(_pattern) + m_layout.extTrackFlags + w * 4);
	}

	RamEditResult RamBridge::setFlag(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _step,
		const RamFlag _flag, const bool _on)
	{
		const bool all = _track == RamEdit::g_allTracks;
		const auto f = static_cast<uint32_t>(_flag);
		if(!valid(_pattern, all ? 0 : _track, _step) || f > 2)
			return RamEditResult::OutOfRange;
		if(m_layout.model == MachineModel::Monomachine)
		{
			if(all || _flag == RamFlag::Accent)
				return RamEditResult::OutOfRange;
			return result(setBit(_mem, mmBlock(_pattern, _flag == RamFlag::Slide ? RamMmTrig::Slide : RamMmTrig::Swing,
				_track), 0, _step, _on));
		}
		if(all)
		{
			return result(setBit(_mem, record(_pattern) + m_layout.flagsAll + f * 4,
				ext(_pattern) + m_layout.extFlagsAll + f * 4, _step, _on));
		}
		const auto word = (f * 16 + static_cast<uint32_t>(_track)) * 4;
		return result(setBit(_mem, trackFlags(_pattern) + g_mdTrackFlagWords + word,
			ext(_pattern) + m_layout.extTrackFlags + word, _step, _on));
	}

	RamEditResult RamBridge::setFlagAll(RamBridgeMemory& _mem, const int _pattern, const RamFlag _flag, const bool _on)
	{
		const auto f = static_cast<uint32_t>(_flag);
		if(!m_layout.trackFlags || _pattern < 0 || _pattern >= m_layout.patterns || f > 2)
			return RamEditResult::OutOfRange;
		const auto addr = trackFlags(_pattern) + f * 4;
		if((get32(_mem, addr) != 0) == _on)
			return RamEditResult::NoChange;
		return result(put32(_mem, addr, _on ? 1 : 0));
	}

	RamEditResult RamBridge::setAccentAmount(RamBridgeMemory& _mem, const int _pattern, const uint8_t _value)
	{
		if(!m_layout.accentAmount || _pattern < 0 || _pattern >= m_layout.patterns || _value > 127)
			return RamEditResult::OutOfRange;
		return result(put8(_mem, record(_pattern) + m_layout.accentAmount, _value));
	}

	RamEditResult RamBridge::setSwing(RamBridgeMemory& _mem, const int _pattern, const int _percent)
	{
		if(_pattern < 0 || _pattern >= m_layout.patterns || _percent < 50 || _percent > 80)
			return RamEditResult::OutOfRange;
		const auto raw = m_layout.model == MachineModel::Machinedrum ? mdSwingRaw(_percent)
			: static_cast<uint32_t>(_percent - 50);
		return result(put32(_mem, record(_pattern) + m_layout.swingAmount, raw));
	}

	RamEditResult RamBridge::setTempoMultiplier(RamBridgeMemory& _mem, const int _pattern, const uint8_t _value)
	{
		const uint8_t max = m_layout.model == MachineModel::Machinedrum ? 3 : 1;
		if(_pattern < 0 || _pattern >= m_layout.patterns || _value > max)
			return RamEditResult::OutOfRange;
		return result(put8(_mem, record(_pattern) + m_layout.tempoMultiplier, _value));
	}

	// The MD's scale setup, one page up to _scale (1-3), before the scale and length are written. The new page is
	// filled only when no track has a trig from its first step to step 64: going to 32 or 48 steps from steps 1-16, to
	// 64 from steps 17-32. Every per-step bit is copied (trigs, accent, slide, swing, the pattern-wide masks and each
	// track's own), and every lock row's cells, rows in use or not; the lock masks stay. Filling the third page also
	// clears the fourth page's bits, though not its lock cells.
	void RamBridge::growScale(RamBridgeMemory& _mem, const int _pattern, const int _scale)
	{
		const int first = _scale * 16;
		for(uint32_t t = 0; t < 16; ++t)
		{
			if(read64(_mem, record(_pattern) + t * 4, ext(_pattern) + t * 4) >> first)
				return;
		}
		const int from = _scale == g_maxScale ? 16 : 0;
		constexpr uint64_t page = 0xffff;
		forEachStepWord(_pattern, [&](const uint32_t _low, const uint32_t _high)
		{
			auto value = read64(_mem, _low, _high);
			value = (value & ~(page << first)) | (value >> from & page) << first;
			if(_scale == 2)
				value &= ~(page << 48);
			write64(_mem, _low, _high, value);
		});
		for(int r = 0; r < m_layout.lockRows; ++r)
			for(int s = 0; s < 16; ++s)
				_mem.write8(cell(_pattern, r, first + s), _mem.read8(cell(_pattern, r, from + s)));
	}

	RamEditResult RamBridge::setScale(RamBridgeMemory& _mem, const int _pattern, const int _scale)
	{
		if(_pattern < 0 || _pattern >= m_layout.patterns || _scale < 0 || _scale > g_maxScale)
			return RamEditResult::OutOfRange;
		const auto lengthAddr = record(_pattern) + m_layout.length;
		const auto length = static_cast<uint8_t>((_scale + 1) * 16);
		if(!m_layout.scale)
		{
			// The MM shows its length rounded up to a page as its scale.
			if((_mem.read8(lengthAddr) + 15) / 16 - 1 == _scale)
				return RamEditResult::NoChange;
			_mem.write8(lengthAddr, length);
			return RamEditResult::Ok;
		}
		const auto scaleAddr = record(_pattern) + m_layout.scale;
		const int current = std::min<int>(_mem.read8(scaleAddr), g_maxScale);
		if(current == _scale)
			return RamEditResult::NoChange;
		for(int s = current + 1; s <= _scale; ++s)
			growScale(_mem, _pattern, s);
		_mem.write8(scaleAddr, static_cast<uint8_t>(_scale));
		_mem.write8(lengthAddr, length);
		return RamEditResult::Ok;
	}

	RamEditResult RamBridge::setMmTrig(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _step,
		const RamMmTrig _block, const bool _on)
	{
		if(m_layout.model != MachineModel::Monomachine || !valid(_pattern, _track, _step) || _block >= RamMmTrig::Count)
			return RamEditResult::OutOfRange;
		return result(setBit(_mem, mmBlock(_pattern, _block, _track), 0, _step, _on));
	}

	RamEditResult RamBridge::setNote(RamBridgeMemory& _mem, const int _pattern, const int _track, const int _step,
		const uint8_t _note)
	{
		if(!m_layout.notes || !valid(_pattern, _track, _step) || _note > 127)
			return RamEditResult::OutOfRange;
		const auto addr = record(_pattern) + m_layout.notes + static_cast<uint32_t>(_track * 64 + _step);
		if(_mem.read8(addr) == g_unlocked)
			return RamEditResult::NoChange;
		return result(put8(_mem, addr, _note));
	}

	uint16_t RamBridge::readTempo(RamBridgeMemory& _mem) const
	{
		if(!m_layout.tempo)
			return 0;
		return static_cast<uint16_t>(_mem.read8(m_layout.tempo) << 8 | _mem.read8(m_layout.tempo + 1));
	}

	uint32_t RamBridge::mdSwingRaw(const int _percent)
	{
		return static_cast<uint32_t>((std::clamp(_percent, 50, 80) - 50) * 32768 + 50) / 100;
	}

	int RamBridge::mdSwingPercent(const uint32_t _raw)
	{
		return 50 + static_cast<int>((uint64_t{_raw} * 100 + 16384) / 32768);
	}

	uint8_t RamBridge::mdAccentValue(const int _level)
	{
		return static_cast<uint8_t>((std::clamp(_level, 0, 15) * 127 + 7) / 15);
	}

	void RamBridge::readFields(RamBridgeMemory& _mem, const int _pattern, RamPatternView& _out) const
	{
		for(auto& flags : _out.flags)
			flags.fill(0);
		_out.flagsAll.fill(0);
		for(auto& block : _out.mmTrigs)
			block.fill(0);
		_out.flagsAllOn = 0;
		_out.accentAmount = 0;
		_out.swing = 50;
		_out.tempoMultiplier = 0;
		_out.scale = 0;
		if(_pattern < 0 || _pattern >= m_layout.patterns)
			return;

		const auto base = record(_pattern);
		const auto swing = get32(_mem, base + m_layout.swingAmount);
		_out.tempoMultiplier = _mem.read8(base + m_layout.tempoMultiplier);
		if(m_layout.model == MachineModel::Monomachine)
		{
			_out.swing = static_cast<uint8_t>(50 + std::min<uint32_t>(swing, 205));
			_out.scale = static_cast<uint8_t>(std::max(0, (_mem.read8(base + m_layout.length) + 15) / 16 - 1));
			for(size_t b = 0; b < _out.mmTrigs.size(); ++b)
				for(int t = 0; t < m_layout.tracks; ++t)
					_out.mmTrigs[b][static_cast<size_t>(t)] =
						read64(_mem, mmBlock(_pattern, static_cast<RamMmTrig>(b), t), 0);
			for(size_t t = 0; t < 6; ++t)
			{
				const auto& slide = _out.mmTrigs[static_cast<size_t>(RamMmTrig::Slide)];
				const auto& swing = _out.mmTrigs[static_cast<size_t>(RamMmTrig::Swing)];
				_out.flags[static_cast<size_t>(RamFlag::Slide)][t] = slide[t];
				_out.flags[static_cast<size_t>(RamFlag::Swing)][t] = swing[t];
			}
			return;
		}

		_out.swing = static_cast<uint8_t>(std::min(mdSwingPercent(swing), 255));
		_out.accentAmount = _mem.read8(base + m_layout.accentAmount);
		_out.scale = _mem.read8(base + m_layout.scale);
		for(uint32_t f = 0; f < 3; ++f)
		{
			_out.flagsAll[f] = read64(_mem, base + m_layout.flagsAll + f * 4,
				ext(_pattern) + m_layout.extFlagsAll + f * 4);
			if(get32(_mem, trackFlags(_pattern) + f * 4))
				_out.flagsAllOn = static_cast<uint8_t>(_out.flagsAllOn | 1u << f);
			for(uint32_t t = 0; t < 16; ++t)
			{
				const auto word = (f * 16 + t) * 4;
				_out.flags[f][t] = read64(_mem, trackFlags(_pattern) + g_mdTrackFlagWords + word,
					ext(_pattern) + m_layout.extTrackFlags + word);
			}
		}
	}

	std::vector<uint8_t> RamBridge::readPatternBytes(RamBridgeMemory& _mem, const int _pattern) const
	{
		std::vector<uint8_t> bytes;
		if(_pattern < 0 || _pattern >= m_layout.patterns)
			return bytes;
		const auto flagBytes = m_layout.trackFlags ? m_layout.trackFlagsStride : 0;
		bytes.reserve(m_layout.patternBytes + m_layout.extBytes + flagBytes);
		for(uint32_t i = 0; i < m_layout.patternBytes; ++i)
			bytes.push_back(_mem.read8(record(_pattern) + i));
		for(uint32_t i = 0; i < m_layout.extBytes; ++i)
			bytes.push_back(_mem.read8(ext(_pattern) + i));
		for(uint32_t i = 0; i < flagBytes; ++i)
			bytes.push_back(_mem.read8(trackFlags(_pattern) + i));
		return bytes;
	}

	void RamBridge::writePatternBytes(RamBridgeMemory& _mem, const int _pattern, const std::vector<uint8_t>& _bytes)
	{
		if(_pattern < 0 || _pattern >= m_layout.patterns)
			return;
		for(uint32_t i = 0; i < m_layout.patternBytes && i < _bytes.size(); ++i)
			_mem.write8(record(_pattern) + i, _bytes[i]);
		for(uint32_t i = 0; i < m_layout.extBytes && m_layout.patternBytes + i < _bytes.size(); ++i)
			_mem.write8(ext(_pattern) + i, _bytes[m_layout.patternBytes + i]);
		const auto flags = m_layout.patternBytes + m_layout.extBytes;
		for(uint32_t i = 0; m_layout.trackFlags && i < m_layout.trackFlagsStride && flags + i < _bytes.size(); ++i)
			_mem.write8(trackFlags(_pattern) + i, _bytes[flags + i]);
	}

	bool RamBridge::submit(const RamEdit& _edit)
	{
		const auto tail = m_tail.load(std::memory_order_relaxed);
		if(tail - m_head.load(std::memory_order_acquire) >= g_queueSize)
			return false;
		m_queue[tail % g_queueSize] = _edit;
		m_tail.store(tail + 1, std::memory_order_release);
		return true;
	}

	uint16_t RamBridge::readMutes(RamBridgeMemory& _mem) const
	{
		if(!m_layout.mutes)
			return 0;
		if(!m_layout.muteStride)
			return static_cast<uint16_t>(_mem.read8(m_layout.mutes) << 8 | _mem.read8(m_layout.mutes + 1));
		uint16_t mutes = 0;
		for(int t = 0; t < m_layout.tracks; ++t)
			if(_mem.read8(m_layout.mutes + static_cast<uint32_t>(t) * m_layout.muteStride))
				mutes = static_cast<uint16_t>(mutes | 1u << t);
		return mutes;
	}

	void RamBridge::readKit(RamBridgeMemory& _mem, RamKitView& _out) const
	{
		const auto kit = m_layout.workingKit;
		_out.name.fill(0);
		for(uint32_t i = 0; i < m_layout.kitNameBytes && i + 1 < _out.name.size(); ++i)
		{
			const auto c = _mem.read8(kit + m_layout.kitName + i);
			if(c < 0x20 || c > 0x7e)
				break;
			_out.name[i] = static_cast<char>(c);
		}
		for(int t = 0; t < 16; ++t)
		{
			auto& params = _out.params[static_cast<size_t>(t)];
			params.fill(0xff);
			_out.machines[static_cast<size_t>(t)] = 0;
			if(t >= m_layout.tracks)
				continue;
			const auto track = static_cast<uint32_t>(t);
			uint32_t machine = 0;
			for(uint32_t i = 0; i < m_layout.kitMachineBytes; ++i)
				machine = machine << 8 | _mem.read8(kit + m_layout.kitMachines + track * m_layout.kitMachineBytes + i);
			_out.machines[static_cast<size_t>(t)] = static_cast<uint16_t>(machine);
			for(uint32_t p = 0; p < m_layout.kitParamCount && p < params.size(); ++p)
				params[p] = _mem.read8(kit + m_layout.kitParams + track * m_layout.kitParamStride + p);
		}
	}

	void RamBridge::service(RamBridgeMemory& _mem, const uint64_t _firmware, const bool _ready)
	{
		const bool available = _firmware == m_layout.firmware;
		m_available.store(available, std::memory_order_relaxed);
		if(!_ready && available)
			return;

		auto head = m_head.load(std::memory_order_relaxed);
		const auto tail = m_tail.load(std::memory_order_acquire);
		for(; head != tail; ++head)
		{
			const auto result = available ? apply(_mem, m_queue[head % g_queueSize]) : RamEditResult::WrongFirmware;
			auto& counter = result == RamEditResult::Ok || result == RamEditResult::NoChange ? m_applied : m_refused;
			counter.fetch_add(1, std::memory_order_relaxed);
			m_head.store(head + 1, std::memory_order_release);
		}
		if(!available)
			return;

		const auto block = m_block.fetch_add(1, std::memory_order_relaxed) + 1;
		const auto play = readPlay(_mem);
		const auto next = play.nextPattern < 0 ? uint64_t{0xff} : static_cast<uint64_t>(play.nextPattern);
		m_play.store(uint64_t{play.pattern} | next << 8 | uint64_t{play.step} << 16 | uint64_t{play.songRow} << 24
			| uint64_t{play.clock} << 32 | uint64_t{block & 0xffffff} << 40, std::memory_order_release);

		const auto watch = m_watch.load(std::memory_order_relaxed);
		if(watch == g_watchNone)
			return;
		readPattern(_mem, watch == g_watchPlaying ? play.pattern : watch, m_scratch);
		readKit(_mem, m_scratch.kit);
		m_scratch.mutes = readMutes(_mem);
		m_scratch.tempo = readTempo(_mem);
		m_scratch.block = block;
		// Never wait for the UI: if it is copying the last view, skip this block's publish.
		if(m_viewMutex.try_lock())
		{
			m_view = m_scratch;
			m_hasView = true;
			m_viewMutex.unlock();
		}
	}

	RamPlayState RamBridge::latestPlay() const
	{
		const auto packed = m_play.load(std::memory_order_acquire);
		RamPlayState state;
		state.pattern = static_cast<uint8_t>(packed);
		const auto next = static_cast<uint8_t>(packed >> 8);
		state.nextPattern = next == 0xff || !m_layout.liveNextPattern ? int16_t{-1} : static_cast<int16_t>(next);
		state.step = static_cast<uint8_t>(packed >> 16);
		state.songRow = static_cast<uint8_t>(packed >> 24);
		state.clock = static_cast<uint8_t>(packed >> 32);
		state.block = static_cast<uint32_t>(packed >> 40);
		return state;
	}

	bool RamBridge::latestPattern(RamPatternView& _out) const
	{
		std::lock_guard<std::mutex> lock(m_viewMutex);
		if(!m_hasView)
			return false;
		_out = m_view;
		return true;
	}
}
