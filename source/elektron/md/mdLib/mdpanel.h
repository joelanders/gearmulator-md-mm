#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "mdtypes.h"

namespace md
{
	// Logical panel controls shared by the MD and MM editors. The physical packet
	// is intentionally resolved only after the device model is known.
	enum class PanelControl : uint8_t
	{
		Trigger1,
		Trigger2,
		Trigger3,
		Trigger4,
		Trigger5,
		Trigger6,
		Trigger7,
		Trigger8,
		Trigger9,
		Trigger10,
		Trigger11,
		Trigger12,
		Trigger13,
		Trigger14,
		Trigger15,
		Trigger16,
		Track1,
		Track2,
		Track3,
		Track4,
		Track5,
		Track6,
		Tempo,
		SynthesisEffectsRouting,
		Function,
		Kit,
		Enter,
		Exit,
		Up,
		Down,
		Left,
		Right,
		BankGroup,
		BankA,
		BankB,
		BankC,
		BankD,
		Record,
		Play,
		Stop,
		DataPageForward,
		DataPageBackward,
		Scale,
		PatternSong,
		TrigSelect,
		SongEnable,
		ClassicExtended,
	};

	// Rotaries send signed deltas rather than scan-row masks, so they are kept
	// separate from PanelControl/PanelPacket.
	enum class PanelEncoder : uint8_t
	{
		DataEntryA,
		DataEntryB,
		DataEntryC,
		DataEntryD,
		DataEntryE,
		DataEntryF,
		DataEntryG,
		DataEntryH,
		Level,
		SoundSelection,
	};

	struct PanelPacket
	{
		uint8_t row = 0;
		uint8_t mask = 0;

		constexpr bool operator==(const PanelPacket& _other) const
		{
			return row == _other.row && mask == _other.mask;
		}
	};

	// Physical encoder switches are distinct from rotation deltas.
	std::optional<PanelPacket> panelEncoderPressPacket(MachineModel _model, PanelEncoder _encoder);

	struct PanelInputQueueStatus
	{
		size_t pendingPackets = 0;
		size_t overflowCount = 0;
		size_t rejectedPackets = 0;
		size_t droppedPulsePackets = 0;
		size_t coalescedRowPackets = 0;
		size_t recoveredRowPackets = 0;
		bool rowRecoveryPending = false;
	};

	// Returns no packet when a logical control is not yet verified for that
	// model. Callers must leave it inert rather than substitute another model's
	// packet.
	std::optional<PanelPacket> panelPacket(MachineModel _model,
		PanelControl _control);

	std::optional<uint8_t> panelEncoderCommand(MachineModel _model,
		PanelEncoder _encoder);

	const char* panelControlName(PanelControl _control);
	const char* panelEncoderName(PanelEncoder _encoder);

	// Button packets are bit masks within a panel scan row. This state holder
	// merges simultaneous presses and removes only the released control's bit.
	class PanelRowState
	{
	public:
		PanelPacket press(const PanelPacket& _packet);
		PanelPacket release(const PanelPacket& _packet);
		uint8_t mask(uint8_t _row) const;
		void reset();

	private:
		static constexpr uint8_t g_firstRow = 0x20;
		static constexpr uint8_t g_lastRow = 0x26;
		static constexpr size_t g_rowCount = g_lastRow - g_firstRow + 1;

		std::array<uint8_t, g_rowCount> m_masks{};
	};

	// Who is holding a panel control. Each source keeps its own row masks.
	enum class PanelInputSource : uint8_t
	{
		Mouse,
		Midi,
		Keyboard,	// computer keyboard holds
		Navigation,	// the editor's queued press/release pulses (arrow taps, page selection)
		Count
	};

	// Row state shared by every source that operates the panel: the machine sees
	// the OR of all of them. A source letting go, or releasing everything when it
	// loses focus, clears only its own bits, so a key held from a MIDI controller
	// stays down while the mouse is used, and the other way round.
	//
	// Not thread safe: the editor and panel MIDI both use it on the message thread.
	class PanelRowMixer
	{
	public:
		// The PanelRowState interface for one source.
		class Port
		{
		public:
			Port(PanelRowMixer& _mixer, const PanelInputSource _source) : m_mixer(_mixer), m_source(_source) {}

			PanelPacket press(const PanelPacket& _packet) { return m_mixer.press(m_source, _packet); }
			PanelPacket release(const PanelPacket& _packet) { return m_mixer.release(m_source, _packet); }
			// This source's bits only.
			uint8_t mask(const uint8_t _row) const { return m_mixer.mask(m_source, _row); }
			// Clears this source's bits in one row and returns what the machine must see.
			PanelPacket releaseRow(const uint8_t _row) { return m_mixer.releaseRow(m_source, _row); }
			// Clears this source's bits in every row without reporting anything; the caller
			// sends the rows it changed.
			void reset() { m_mixer.reset(m_source); }
			// What the machine sees in a row: every source's bits.
			PanelPacket combined(const uint8_t _row) const { return { _row, m_mixer.mask(_row) }; }

		private:
			PanelRowMixer& m_mixer;
			const PanelInputSource m_source;
		};

		Port port(const PanelInputSource _source) { return Port(*this, _source); }

		// Each returns the combined row the machine must see.
		PanelPacket press(PanelInputSource _source, const PanelPacket& _packet);
		PanelPacket release(PanelInputSource _source, const PanelPacket& _packet);
		PanelPacket releaseRow(PanelInputSource _source, uint8_t _row);
		void reset(PanelInputSource _source);

		uint8_t mask(PanelInputSource _source, uint8_t _row) const;
		uint8_t mask(uint8_t _row) const;	// all sources

	private:
		PanelPacket combined(uint8_t _row) const;

		std::array<PanelRowState, static_cast<size_t>(PanelInputSource::Count)> m_sources;
	};

	// Cross-thread ingress for complete UART2 panel packets. This is a bounded MPSC
	// ring: any thread may tryPush(), while exactly one emulation thread drains it.
	// It neither allocates nor waits. A full queue rejects the complete packet and
	// increments overflowCount(); rejected row state is retained for authoritative
	// recovery, while pulse commands remain best effort.
	class PanelInputQueue
	{
	public:
		static constexpr size_t g_capacityPackets = 512;
		static constexpr size_t g_maxDrainPackets = 128;
		using DrainBuffer = std::array<PanelPacket, g_maxDrainPackets>;

		PanelInputQueue();
		bool tryPush(uint8_t _command, uint8_t _argument);
		bool push(uint8_t _command, uint8_t _argument)
		{
			return tryPush(_command, _argument);
		}
		// Advisory counted-work gate for the emulation thread. The producer publishes
		// the count before the slot sequence, so true may briefly precede a drainable
		// packet; drain()'s sequence acquire remains the packet-publication authority.
		// False never consumes a wake: FIFO count or retained recovery remains visible
		// until the consumer drains it.
		bool hasPending() const
		{
			return m_pendingPackets.load(std::memory_order_acquire) != 0
				|| (m_rowRecoveryPublication.load(std::memory_order_acquire)
					& g_recoveryPending) != 0;
		}
		// Retained byte-count convention for Hardware::getPendingPanelInputBytes().
		size_t size() const;
		size_t pendingPackets() const;
		size_t overflowCount() const;
		PanelInputQueueStatus status() const;
		size_t drain(DrainBuffer& _destination,
			size_t _maximumPackets = g_maxDrainPackets);

	private:
		friend struct PanelInputQueueTestAccess;
		struct Slot
		{
			std::atomic<size_t> sequence{0};
			PanelPacket packet{};
		};
		static constexpr uint8_t g_firstRow = 0x20;
		static constexpr uint8_t g_lastRow = 0x26;
		static constexpr size_t g_rowCount = g_lastRow - g_firstRow + 1;
		static constexpr size_t g_recoveryPending = 1;

		static constexpr bool isRowState(const uint8_t _command)
		{
			return _command >= g_firstRow && _command <= g_lastRow;
		}
		bool tryPushFifo(uint8_t _command, uint8_t _argument);
		void retainRowRecovery();

		static_assert(std::atomic<size_t>::is_always_lock_free,
			"PanelInputQueue requires lock-free size_t atomics");
		static_assert(std::atomic<uint8_t>::is_always_lock_free,
			"PanelInputQueue requires lock-free byte atomics");
		std::array<Slot, g_capacityPackets> m_slots{};
		std::atomic<size_t> m_enqueuePosition{0};
		size_t m_dequeuePosition = 0; // single-consumer-owned
		// Producers join before inspecting recovery state. The consumer closes the
		// admission gate before accepting a recovery snapshot, then waits for this
		// count to reach zero so no older FIFO reservation can publish afterward.
		std::atomic<size_t> m_inFlightProducers{0};
		std::atomic<bool> m_recoveryAdmissionClosed{false};
		std::atomic<size_t> m_pendingPackets{0};
		std::atomic<size_t> m_overflowCount{0};
		std::array<std::atomic<uint8_t>, g_rowCount> m_recoveryRows{};
		// Low bit means recovery is pending; the remaining bits form a publication
		// revision so a producer racing the consumer cannot clear newer row state.
		std::atomic<size_t> m_rowRecoveryPublication{0};
		std::atomic<size_t> m_rejectedPackets{0};
		std::atomic<size_t> m_droppedPulsePackets{0};
		std::atomic<size_t> m_coalescedRowPackets{0};
		std::atomic<size_t> m_recoveredRowPackets{0};
	};
}
