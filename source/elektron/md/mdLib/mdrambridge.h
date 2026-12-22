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
		// The working kit's number, and the saved kits: kitBytes from kitData in the working kit are kitBytes in the
		// table at savedKits, one after another.
		uint32_t kitNumber, kitData, kitBytes, savedKits;
		int kits;
		uint32_t kitLfos, kitLfoStride, kitEffects;	// MD: each track's LFO, and the master effects; zero on the MM
		// The track mutes, global as on the machine: the MD's are a big-endian 16-bit mask, bit t for track t; the MM's
		// a byte per track, muteStride apart, nonzero for muted.
		uint32_t mutes, muteStride;
		// MD accent, slide and swing, each a pair of big-endian 32-bit words, steps 1-32 and 33-64. The pattern-wide
		// masks are at flagsAll in the first record and extFlagsAll in the second. Each track's own are in an array of
		// trackFlagsStride-byte entries at trackFlags, one per pattern: the three "all" switches as 32-bit words, then
		// 16 words of accent, of slide and of swing for steps 1-32; steps 33-64 are at extTrackFlags in the second
		// record. All zero on the MM, whose slide and swing are trig blocks (RamMmTrig).
		uint32_t flagsAll, extFlagsAll;
		uint32_t trackFlags, trackFlagsStride, extTrackFlags;
		// Pattern record offsets. swingAmount is a big-endian 32-bit word; accentAmount and scale are zero on the MM,
		// which has no accent and keeps only the length.
		uint32_t swingAmount, accentAmount, tempoMultiplier, scale;
		uint32_t tempo;	// the tempo the sequencer runs at, bpm x 24, big-endian 16-bit
	};

	// The trig masks beside the plain trigs. The MM has no accent.
	enum class RamFlag : uint8_t
	{
		Accent,
		Slide,
		Swing
	};

	// The MM's 13 trig blocks, in record order, each six big-endian 64-bit masks, bit s = step s + 1. A trig placed
	// from the panel sets Amp, Filter, Lfo and Note, and writes the step's note; the panel's trig select places Amp,
	// Filter or Lfo alone, with no note. Off ends the note before it (FUNCTION + trig), which is how the MM sets a
	// note's length. The Midi blocks are the MIDI tracks' twins; Chord was not seen set.
	enum class RamMmTrig : uint8_t
	{
		Amp,
		Filter,
		Lfo,
		Off,
		MidiOn,
		MidiOff,
		Note,
		Chord,
		MidiNote,
		Slide,
		Swing,
		MidiSlide,
		MidiSwing,
		Count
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
		int number = -1;		// 0-based, the saved kit it was loaded from or last saved as
		bool unsaved = false;	// it plays differently from that one; only in a published view
		std::array<char, 17> name{};
		std::array<uint16_t, 16> machines{};
		std::array<std::array<uint8_t, 64>, 16> params{};	// by lock parameter number; 0xff where the kit has none
		// MD: each LFO's track, parameter, two shapes and update mode, and eight parameters each of the gate box, the
		// rhythm echo, the EQ and the dynamics. All zero on the MM, which has them among the parameters.
		std::array<std::array<uint8_t, 5>, 16> lfos{};
		std::array<uint8_t, 32> effects{};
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
		uint64_t samples = 0;	// the machine had run since the bridge began: its own time, which stops when it does
		// Accent, slide and swing by RamFlag: each track's own, and on the MD a pattern-wide mask of each that plays
		// for every track while its "all" switch (the panel's ALL) is on. effectiveFlags() gives what a track plays.
		std::array<std::array<uint64_t, 16>, 3> flags{};
		std::array<uint64_t, 3> flagsAll{};
		uint8_t flagsAllOn = 0;		// MD: bit f set while RamFlag f plays from flagsAll
		uint8_t accentAmount = 0;	// MD: 0-127; the panel shows value / 8 and sets mdAccentValue()'s
		uint8_t swing = 50;			// percent, 50-80
		uint8_t tempoMultiplier = 0;	// MD: 0-3 for 1x, 2x, 3/4x, 3/2x; MM: 0-1 for 1x, 2x
		uint8_t scale = 0;			// pages of 16 steps, less one. The MM keeps none, so it follows from the length.
		std::array<std::array<uint64_t, 6>, static_cast<size_t>(RamMmTrig::Count)> mmTrigs{};	// MM, by RamMmTrig
		uint16_t tempo = 0;			// bpm x 24, global
	};

	// What a track plays of RamFlag _flag: the pattern-wide mask while the MD's "all" switch for it is on, else its
	// own.
	inline uint64_t effectiveFlags(const RamPatternView& _view, const RamFlag _flag, const int _track)
	{
		const auto f = static_cast<size_t>(_flag);
		if(_view.flagsAllOn >> f & 1)
			return _view.flagsAll[f];
		return _track >= 0 && _track < 16 ? _view.flags[f][static_cast<size_t>(_track)] : 0;
	}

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
			Length,				// the pattern's length, in value
			Flag,				// accent, slide or swing (param: RamFlag) on a step; track g_allTracks: the MD's
								// pattern-wide mask
			FlagAll,			// MD: whether RamFlag param plays from the pattern-wide mask
			AccentAmount,		// MD: value 0-127
			Swing,				// value: percent, 50-80
			TempoMultiplier,	// value
			Scale,				// value: pages of 16 steps less one, 0-3, as the panel's scale setup sets it
			MmTrig,				// MM: one trig block's bit (param: RamMmTrig) on a step
			Note				// MM: the note (value) of a step that has one, trig untouched
		};

		static constexpr uint8_t g_allTracks = 0xff;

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
		// Room for a whole pattern moved or pasted at once, every trig with its locks and flags; a block takes at most
		// g_editsPerBlock of them, so the audio thread's work stays bounded, and the rest wait for the next.
		static constexpr uint32_t g_queueSize = 16384;
		static constexpr uint32_t g_editsPerBlock = 256;
		static constexpr int g_minLength = 2;
		// The working kit is compared with its saved one this often, and only saved once it and its number have been
		// still for so long: the firmware loads a kit well within a millisecond, so never halfway through.
		static constexpr uint32_t g_kitLookSamples = g_samplerate / 100;
		static constexpr uint32_t g_kitStillSamples = g_samplerate / 20;

		explicit RamBridge(MachineModel _model);

		static const RamBridgeLayout& layoutFor(MachineModel _model);
		const RamBridgeLayout& layout() const { return m_layout; }

		// Direct access: emulation thread only, or with the device lock held.
		RamPlayState readPlay(RamBridgeMemory& _mem) const;
		void readPattern(RamBridgeMemory& _mem, int _pattern, RamPatternView& _out) const;
		void readKit(RamBridgeMemory& _mem, RamKitView& _out) const;
		// Whether the working kit plays differently from its saved one. The name has no say: the firmware gives an empty
		// kit one as it loads it.
		bool isKitUnsaved(RamBridgeMemory& _mem) const;
		uint16_t readMutes(RamBridgeMemory& _mem) const;
		RamEditResult setTrig(RamBridgeMemory& _mem, int _pattern, int _track, int _step, bool _on, uint8_t _note = 0x30);
		RamEditResult setLock(RamBridgeMemory& _mem, int _pattern, int _track, int _param, int _step, uint8_t _value);
		RamEditResult clearLock(RamBridgeMemory& _mem, int _pattern, int _track, int _param, int _step);
		RamEditResult setSongRowPattern(RamBridgeMemory& _mem, int _row, uint8_t _pattern);
		// A pattern's length, 2 to 64 steps, as the panel's scale setup sets it. The MD holds a pattern in pages of 16
		// steps, its scale: a length past the pages it has adds pages as setScale does, and a shorter length keeps
		// them, so a longer one brings their steps back. The MM plays a new length at once; the
		// MD, playing, takes it as the pattern next starts over.
		RamEditResult setLength(RamBridgeMemory& _mem, int _pattern, int _length);
		// Accent, slide or swing on one step of a track's own mask, or with _track RamEdit::g_allTracks of the MD's
		// pattern-wide one. Either is kept whatever the "all" switch says, as on the panel.
		RamEditResult setFlag(RamBridgeMemory& _mem, int _pattern, int _track, int _step, RamFlag _flag, bool _on);
		RamEditResult setFlagAll(RamBridgeMemory& _mem, int _pattern, RamFlag _flag, bool _on);
		RamEditResult setAccentAmount(RamBridgeMemory& _mem, int _pattern, uint8_t _value);
		RamEditResult setSwing(RamBridgeMemory& _mem, int _pattern, int _percent);
		RamEditResult setTempoMultiplier(RamBridgeMemory& _mem, int _pattern, uint8_t _value);
		// As the scale setup's scale field, pressed up until it shows _scale, or down for a smaller one: the length
		// becomes the scale's. On the MD each page added on the way up may be filled from the pages before it, as the
		// firmware does; a smaller scale keeps the steps beyond it. The MM keeps only the length: this writes the
		// record's, not the copies the sequencer plays the loaded pattern from.
		RamEditResult setScale(RamBridgeMemory& _mem, int _pattern, int _scale);
		RamEditResult setMmTrig(RamBridgeMemory& _mem, int _pattern, int _track, int _step, RamMmTrig _block, bool _on);
		// As holding the step's trig and pressing Right on the panel: only the note changes. A step takes one if it has
		// a trig of any kind, a trigless one or a part placed alone included, as the panel gives it.
		RamEditResult setNote(RamBridgeMemory& _mem, int _pattern, int _track, int _step, uint8_t _note);
		uint16_t readTempo(RamBridgeMemory& _mem) const;
		// The MD keeps swing as (percent - 50) * 16384 / 50, rounded; the MM as percent - 50.
		static uint32_t mdSwingRaw(int _percent);
		static int mdSwingPercent(uint32_t _raw);
		// The MD's accent amount as the panel sets it: level 0-15 kept as level * 127 / 15, rounded.
		static uint8_t mdAccentValue(int _level);
		RamEditResult apply(RamBridgeMemory& _mem, const RamEdit& _edit);
		// The pattern's records: the MM's one; the MD's two, then its entry of per-track accent, slide and swing.
		std::vector<uint8_t> readPatternBytes(RamBridgeMemory& _mem, int _pattern) const;
		void writePatternBytes(RamBridgeMemory& _mem, int _pattern, const std::vector<uint8_t>& _bytes);

		// Any one producer thread. False when the queue is full.
		bool submit(const RamEdit& _edit);
		// g_watchNone (default) publishes no pattern, g_watchPlaying the one being played.
		void watchPattern(const int _pattern) { m_watch.store(_pattern, std::memory_order_relaxed); }

		// Emulation thread, once per block of _samples, with the running image's fingerprint. On another image queued
		// edits are refused and nothing is read. With _ready false (firmware still booting, or a project state restore
		// pending) queued edits are kept and nothing is published.
		void service(RamBridgeMemory& _mem, uint64_t _firmware, bool _ready, uint32_t _samples);

		// Any thread.
		// Saves the working kit over its saved one, as SAVE KIT does, if it is still kit _number once it can be. A SysEx
		// save names its kit too, but the machine may have loaded another by the time it arrives.
		void saveKit(const int _number) { m_saveKit.store(_number, std::memory_order_relaxed); }
		// While on, the working kit is saved whenever it has changed and been still.
		void setAutoSaveKit(const bool _on) { m_autoSaveKit.store(_on, std::memory_order_relaxed); }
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
		uint32_t trackFlags(int _pattern) const;
		uint32_t mmBlock(int _pattern, RamMmTrig _block, int _track) const;
		static uint64_t read64(RamBridgeMemory& _mem, uint32_t _low, uint32_t _high);
		static bool write64(RamBridgeMemory& _mem, uint32_t _low, uint32_t _high, uint64_t _value);
		static bool setBit(RamBridgeMemory& _mem, uint32_t _low, uint32_t _high, int _step, bool _on);
		template<typename F> void forEachStepWord(int _pattern, F&& _f) const;
		void growScale(RamBridgeMemory& _mem, int _pattern, int _scale);
		void readFields(RamBridgeMemory& _mem, int _pattern, RamPatternView& _out) const;
		uint32_t savedKit(int _number) const { return m_layout.savedKits + static_cast<uint32_t>(_number) * m_layout.kitBytes; }
		bool isKitName(uint32_t _offset) const;		// by the offset in the kit's data
		void serviceKit(RamBridgeMemory& _mem, uint32_t _samples);

		const RamBridgeLayout& m_layout;
		std::vector<RamEdit> m_queue = std::vector<RamEdit>(g_queueSize);
		std::atomic<uint32_t> m_head{0};
		std::atomic<uint32_t> m_tail{0};
		std::atomic<uint64_t> m_play{0};
		std::atomic<uint32_t> m_block{0};
		std::atomic<uint32_t> m_applied{0};
		std::atomic<uint32_t> m_refused{0};
		std::atomic<int> m_watch{g_watchNone};
		std::atomic<bool> m_available{false};
		std::atomic<int> m_saveKit{-1};
		std::atomic<bool> m_autoSaveKit{false};
		// Emulation thread: the working kit as last looked at.
		std::vector<uint8_t> m_kitData;
		int m_kitNumber = -1;
		bool m_kitUnsaved = false;
		uint64_t m_samples = 0;		// serviced
		uint32_t m_kitLook = 0;		// samples since that look
		uint32_t m_kitStill = 0;	// samples it had been the same for
		mutable std::mutex m_viewMutex;	// the emulation thread only ever try_locks it
		RamPatternView m_view;
		RamPatternView m_scratch;
		bool m_hasView = false;
	};
}
