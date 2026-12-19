#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include "mdtypes.h"

namespace md
{
	// Reads and edits the sequencer state of Machinedrum UW OS 1.63 and Monomachine OS 1.32b in place, in the patch
	// RAM the firmware plays from. Each map holds for one firmware image only, named by its fingerprint: on any
	// other image (another OS version, custom firmware) the bridge stays off, refuses every edit and touches no
	// memory. Edits follow the firmware's own rules (lock rows kept sorted by track then parameter, rows inserted and
	// removed in place, a trig's locks removed with it); firmware tests compare the result byte for byte with edits
	// made on the emulated front panel.
	//
	// Threading: the direct functions run on the emulation thread or under the plugin's device lock. Other threads
	// submit() edits and read latestPlay()/latestPattern(); Device::processAudio calls service() once per block,
	// before the machine renders, so an edit never lands half-applied while the firmware runs.

	class RamBridgeMemory
	{
	public:
		virtual ~RamBridgeMemory() = default;
		virtual uint8_t read8(uint32_t _addr) = 0;
		virtual void write8(uint32_t _addr, uint8_t _value) = 0;
	};

	class Microcontroller;

	// The 68k bus as the firmware sees it.
	class MicrocontrollerRamBridgeMemory final : public RamBridgeMemory
	{
	public:
		explicit MicrocontrollerRamBridgeMemory(Microcontroller& _uc) : m_uc(_uc) {}
		uint8_t read8(uint32_t _addr) override;
		void write8(uint32_t _addr, uint8_t _value) override;

	private:
		Microcontroller& m_uc;
	};

	struct RamBridgeLayout
	{
		MachineModel model;
		uint64_t firmware;	// fingerprint of the image this map was made on
		int tracks, steps, lockRows, lockParams, patterns, songRows;
		uint32_t patternBase, patternStride, patternBytes;
		uint32_t extBase, extStride, extBytes;	// MD steps 33-64 record, zero on the MM
		uint32_t lockMasks, locksUsed, length;	// pattern record offsets; locksUsed is zero on the MD
		uint32_t notes;							// MM per-step notes, zero on the MD
		uint32_t workingSong, songRowBytes;
		uint32_t livePattern, liveNextPattern, liveStep, liveSongRow, liveClock;	// liveNextPattern: MM only
		uint32_t workingKit, kitName, kitNameBytes;	// the kit the sequencer plays with
		uint32_t kitParams, kitParamStride, kitParamCount;	// parameter p of track t at kitParams + t * stride + p
		uint32_t kitMachines, kitMachineBytes;	// big-endian machine id per track
		// The track mutes, global as on the machine: the MD's are a big-endian 16-bit mask, bit t for track t; the MM's
		// a byte per track, muteStride apart, nonzero for muted.
		uint32_t mutes, muteStride;
	};

	struct RamPlayState
	{
		uint8_t pattern = 0;		// 0-127
		int16_t nextPattern = -1;	// MM: the next song row's pattern, set about two steps early; -1 on the MD
		uint8_t step = 0;			// step within the pattern, 0-based
		uint8_t songRow = 0;
		uint8_t clock = 0;			// steps since Play, wrapping at 256; it only moves while playing
		uint32_t block = 0;			// service() count when this was taken
	};

	struct RamLockRow
	{
		uint8_t track = 0;
		uint8_t param = 0;
		std::array<uint8_t, 64> values{};	// per step; 0xff = not locked on that step
	};

	// The working kit: each track's machine and its parameters' own values, the ones a trig without a lock plays.
	struct RamKitView
	{
		std::array<char, 17> name{};
		std::array<uint16_t, 16> machines{};
		std::array<std::array<uint8_t, 64>, 16> params{};	// by lock parameter number; 0xff where the kit has none
	};

	struct RamPatternView
	{
		int pattern = -1;
		uint8_t length = 0;
		std::array<uint64_t, 16> trigs{};	// bit s = step s + 1 (MM: the amp trigs)
		std::array<std::array<uint8_t, 64>, 6> notes{};	// MM: per track and step, 0xff = none; all 0xff on the MD
		std::array<RamLockRow, 64> rows{};	// in the firmware's order
		int rowCount = 0;
		RamKitView kit;
		uint16_t mutes = 0;	// the machine's track mutes, bit t for track t: global, not the pattern's
		uint32_t block = 0;
	};

	enum class RamEditResult : uint8_t
	{
		Ok,
		NoChange,
		OutOfRange,
		NoFreeRow,
		NotReady,
		WrongFirmware
	};

	struct RamEdit
	{
		enum class Kind : uint8_t
		{
			Trig,
			Lock,
			Unlock,
			SongPattern,
			Length		// the pattern's length, in value
		};

		Kind kind = Kind::Trig;
		uint8_t pattern = 0;
		uint8_t track = 0;
		uint8_t step = 0;
		uint8_t param = 0;
		uint8_t value = 0;
		bool on = true;
		uint16_t row = 0;		// SongPattern: row of the working song
		uint8_t note = 0x30;	// MM trig on: the step's note. The panel's choice depends on state, so the caller picks.
	};

	class RamBridge
	{
	public:
		static constexpr int g_watchNone = -2;
		static constexpr int g_watchPlaying = -1;
		static constexpr uint32_t g_queueSize = 256;
		static constexpr int g_minLength = 2;

		explicit RamBridge(MachineModel _model);

		static const RamBridgeLayout& layoutFor(MachineModel _model);
		const RamBridgeLayout& layout() const { return m_layout; }

		// Direct access: emulation thread only, or with the device lock held.
		RamPlayState readPlay(RamBridgeMemory& _mem) const;
		void readPattern(RamBridgeMemory& _mem, int _pattern, RamPatternView& _out) const;
		void readKit(RamBridgeMemory& _mem, RamKitView& _out) const;
		uint16_t readMutes(RamBridgeMemory& _mem) const;
		RamEditResult setTrig(RamBridgeMemory& _mem, int _pattern, int _track, int _step, bool _on, uint8_t _note = 0x30);
		RamEditResult setLock(RamBridgeMemory& _mem, int _pattern, int _track, int _param, int _step, uint8_t _value);
		RamEditResult clearLock(RamBridgeMemory& _mem, int _pattern, int _track, int _param, int _step);
		RamEditResult setSongRowPattern(RamBridgeMemory& _mem, int _row, uint8_t _pattern);
		// A pattern's length, 2 to 64 steps, as the panel's scale setup sets it. The MD holds a pattern in pages of 16
		// steps, its scale: a length past the pages it has adds pages, each filled as the scale setup fills it, and a
		// shorter length keeps them, so a longer one brings their steps back. The MM plays a new length at once; the
		// MD, playing, takes it as the pattern next starts over.
		RamEditResult setLength(RamBridgeMemory& _mem, int _pattern, int _length);
		RamEditResult apply(RamBridgeMemory& _mem, const RamEdit& _edit);
		std::vector<uint8_t> readPatternBytes(RamBridgeMemory& _mem, int _pattern) const;
		void writePatternBytes(RamBridgeMemory& _mem, int _pattern, const std::vector<uint8_t>& _bytes);

		// Any one producer thread.
		bool submit(const RamEdit& _edit);
		// g_watchNone (default) publishes no pattern, g_watchPlaying the one being played.
		void watchPattern(const int _pattern) { m_watch.store(_pattern, std::memory_order_relaxed); }

		// Emulation thread, once per block, with the running image's fingerprint. On another image queued edits are
		// refused and nothing is read. With _ready false (firmware still booting, or a project state restore
		// pending) queued edits are kept and nothing is published.
		void service(RamBridgeMemory& _mem, uint64_t _firmware, bool _ready);

		// Any thread.
		// False until the first block, and whenever the running image is not the one this map was made on.
		bool isAvailable() const { return m_available.load(std::memory_order_relaxed); }
		RamPlayState latestPlay() const;
		bool latestPattern(RamPatternView& _out) const;
		uint32_t appliedCount() const { return m_applied.load(std::memory_order_relaxed); }
		uint32_t refusedCount() const { return m_refused.load(std::memory_order_relaxed); }

	private:
		bool valid(int _pattern, int _track, int _step) const;
		uint32_t record(int _pattern) const;
		uint32_t ext(int _pattern) const;
		uint32_t cell(int _pattern, int _row, int _step) const;
		uint32_t maskAddr(int _pattern, int _track, int _param, uint8_t& _bit) const;
		bool maskBit(RamBridgeMemory& _mem, int _pattern, int _track, int _param) const;
		void setMaskBit(RamBridgeMemory& _mem, int _pattern, int _track, int _param, bool _on);
		int rank(RamBridgeMemory& _mem, int _pattern, int _track, int _param) const;
		int rowsUsed(RamBridgeMemory& _mem, int _pattern) const;
		void moveRow(RamBridgeMemory& _mem, int _pattern, int _from, int _to);
		void fillRow(RamBridgeMemory& _mem, int _pattern, int _row, uint8_t _value);
		bool rowEmpty(RamBridgeMemory& _mem, int _pattern, int _row) const;
		void removeRow(RamBridgeMemory& _mem, int _pattern, int _track, int _param);
		void addToLockCount(RamBridgeMemory& _mem, int _pattern, int _delta);
		static uint32_t stepBit(uint32_t _low, uint32_t _high, int _step, uint8_t& _bit);
		template<typename F> void forEachWord(int _pattern, bool _trigs, F&& _f) const;
		void copyStep(RamBridgeMemory& _mem, int _pattern, int _from, int _to);
		void addPage(RamBridgeMemory& _mem, int _pattern);

		const RamBridgeLayout& m_layout;
		std::array<RamEdit, g_queueSize> m_queue{};
		std::atomic<uint32_t> m_head{0};
		std::atomic<uint32_t> m_tail{0};
		std::atomic<uint64_t> m_play{0};
		std::atomic<uint32_t> m_block{0};
		std::atomic<uint32_t> m_applied{0};
		std::atomic<uint32_t> m_refused{0};
		std::atomic<int> m_watch{g_watchNone};
		std::atomic<bool> m_available{false};
		mutable std::mutex m_viewMutex;	// the emulation thread only ever try_locks it
		RamPatternView m_view;
		RamPatternView m_scratch;
		bool m_hasView = false;
	};
}
