#include "mdpanel.h"

#include <algorithm>
#include <iterator>

namespace md
{
	namespace
	{
		constexpr bool isTrigger(const PanelControl _control)
		{
			return _control >= PanelControl::Trigger1
				&& _control <= PanelControl::Trigger16;
		}

		constexpr bool isTrack(const PanelControl _control)
		{
			return _control >= PanelControl::Track1
				&& _control <= PanelControl::Track6;
		}

		constexpr uint8_t controlIndex(const PanelControl _control,
			const PanelControl _first)
		{
			return static_cast<uint8_t>(static_cast<uint8_t>(_control)
				- static_cast<uint8_t>(_first));
		}

		constexpr PanelPacket packet(const uint8_t _row, const uint8_t _mask)
		{
			return {_row, _mask};
		}

		class ScopedInFlightProducer
		{
		public:
			explicit ScopedInFlightProducer(std::atomic<size_t>& _count)
				: m_count(_count)
			{
				m_count.fetch_add(1, std::memory_order_seq_cst);
			}

			~ScopedInFlightProducer()
			{
				m_count.fetch_sub(1, std::memory_order_seq_cst);
			}

			ScopedInFlightProducer(const ScopedInFlightProducer&) = delete;
			ScopedInFlightProducer& operator=(const ScopedInFlightProducer&) = delete;

		private:
			std::atomic<size_t>& m_count;
		};
	}

	std::optional<PanelPacket> panelPacket(const MachineModel _model,
		const PanelControl _control)
	{
		if(isTrigger(_control))
		{
			const uint8_t index = controlIndex(_control, PanelControl::Trigger1);
			return packet(static_cast<uint8_t>(0x20 + (index >> 3)),
				static_cast<uint8_t>(1u << (index & 7)));
		}

		if(_model == MachineModel::Monomachine && isTrack(_control))
		{
			const uint8_t index = controlIndex(_control, PanelControl::Track1);
			return packet(0x22, static_cast<uint8_t>(0x80u >> index));
		}

		if(_model == MachineModel::Machinedrum)
		{
			switch(_control)
			{
			case PanelControl::Tempo: return packet(0x22, 0x01);
			case PanelControl::SynthesisEffectsRouting: return packet(0x22, 0x10);
			case PanelControl::Record: return packet(0x22, 0x02);
			case PanelControl::Play: return packet(0x22, 0x04);
			case PanelControl::Stop: return packet(0x22, 0x08);
			case PanelControl::PatternSong: return packet(0x22, 0x20);
			case PanelControl::Kit: return packet(0x22, 0x40);
			case PanelControl::Scale: return packet(0x22, 0x80);
			case PanelControl::BankA: return packet(0x23, 0x01);
			case PanelControl::BankB: return packet(0x23, 0x02);
			case PanelControl::BankC: return packet(0x23, 0x04);
			case PanelControl::BankD: return packet(0x23, 0x08);
			case PanelControl::Exit: return packet(0x23, 0x10);
			case PanelControl::Left: return packet(0x23, 0x20);
			case PanelControl::Down: return packet(0x23, 0x40);
			case PanelControl::Right: return packet(0x23, 0x80);
			case PanelControl::ClassicExtended: return packet(0x24, 0x01);
			case PanelControl::Function: return packet(0x24, 0x02);
			case PanelControl::BankGroup: return packet(0x24, 0x04);
			case PanelControl::Enter: return packet(0x24, 0x08);
			case PanelControl::Up: return packet(0x24, 0x10);
			default: return std::nullopt;
			}
		}

		switch(_control)
		{
		case PanelControl::Tempo: return packet(0x23, 0x01);
		case PanelControl::Function: return packet(0x23, 0x02);
		case PanelControl::Kit: return packet(0x23, 0x04); // MM: KIT/SONG SETUP.
		case PanelControl::Enter: return packet(0x23, 0x10);
		case PanelControl::Exit: return packet(0x23, 0x20);
		case PanelControl::Up: return packet(0x23, 0x40);
		case PanelControl::Left: return packet(0x23, 0x80);
		case PanelControl::Down: return packet(0x24, 0x01);
		case PanelControl::Right: return packet(0x24, 0x02);
		case PanelControl::BankGroup: return packet(0x24, 0x04);
		case PanelControl::BankA: return packet(0x24, 0x08);
		case PanelControl::BankB: return packet(0x24, 0x10);
		case PanelControl::BankC: return packet(0x24, 0x20);
		case PanelControl::BankD: return packet(0x24, 0x40);
		case PanelControl::Record: return packet(0x24, 0x80);
		case PanelControl::Play: return packet(0x25, 0x01);
		case PanelControl::Stop: return packet(0x25, 0x02);
		case PanelControl::DataPageForward: return packet(0x25, 0x04);
		case PanelControl::DataPageBackward: return packet(0x25, 0x08);
		case PanelControl::Scale: return packet(0x22, 0x01);
		case PanelControl::TrigSelect: return packet(0x22, 0x02);
		case PanelControl::SongEnable: return packet(0x23, 0x08);
		default: return std::nullopt;
		}
	}

	std::optional<PanelPacket> panelEncoderPressPacket(const MachineModel _model,
		const PanelEncoder _encoder)
	{
		// Stock MD 1.63 / MM 1.32b panel-UART behavior is exercised by
		// encoderPressFirmwareTest through visible parameter-lock inversion.
		const auto index = static_cast<uint8_t>(_encoder);
		if(index > static_cast<uint8_t>(PanelEncoder::DataEntryH))
			return {};
		return PanelPacket{static_cast<uint8_t>(_model == MachineModel::Machinedrum ? 0x25 : 0x26),
			static_cast<uint8_t>(1u << index)};
	}

	std::optional<uint8_t> panelEncoderCommand(const MachineModel _model,
		const PanelEncoder _encoder)
	{
		const auto index = static_cast<uint8_t>(_encoder);
		if(index <= static_cast<uint8_t>(PanelEncoder::DataEntryH))
			return static_cast<uint8_t>(0x30 + index);
		if(_encoder == PanelEncoder::Level)
			return 0x38;
		if(_encoder == PanelEncoder::SoundSelection &&
			_model == MachineModel::Machinedrum)
			return 0x39;
		return std::nullopt;
	}

	const char* panelControlName(const PanelControl _value)
	{
		static constexpr const char* names[] = {
			"Trigger1",
			"Trigger2",
			"Trigger3",
			"Trigger4",
			"Trigger5",
			"Trigger6",
			"Trigger7",
			"Trigger8",
			"Trigger9",
			"Trigger10",
			"Trigger11",
			"Trigger12",
			"Trigger13",
			"Trigger14",
			"Trigger15",
			"Trigger16",
			"Track1",
			"Track2",
			"Track3",
			"Track4",
			"Track5",
			"Track6",
			"Tempo",
			"SynthesisEffectsRouting",
			"Function",
			"Kit",
			"Enter",
			"Exit",
			"Up",
			"Down",
			"Left",
			"Right",
			"BankGroup",
			"BankA",
			"BankB",
			"BankC",
			"BankD",
			"Record",
			"Play",
			"Stop",
			"DataPageForward",
			"DataPageBackward",
			"Scale",
			"PatternSong",
			"TrigSelect",
			"SongEnable",
			"ClassicExtended"
		};
		static_assert(std::size(names) == static_cast<size_t>(PanelControl::ClassicExtended) + 1);
		const auto index = static_cast<size_t>(_value);
		return index < std::size(names) ? names[index] : "Unknown";
	}

	const char* panelEncoderName(const PanelEncoder _value)
	{
		static constexpr const char* names[] = {
			"DataEntryA",
			"DataEntryB",
			"DataEntryC",
			"DataEntryD",
			"DataEntryE",
			"DataEntryF",
			"DataEntryG",
			"DataEntryH",
			"Level",
			"SoundSelection"
		};
		static_assert(std::size(names) == static_cast<size_t>(PanelEncoder::SoundSelection) + 1);
		const auto index = static_cast<size_t>(_value);
		return index < std::size(names) ? names[index] : "Unknown";
	}

	PanelPacket PanelRowState::press(const PanelPacket& _packet)
	{
		if(_packet.row < g_firstRow || _packet.row > g_lastRow)
			return _packet;
		auto& rowMask = m_masks[_packet.row - g_firstRow];
		rowMask = static_cast<uint8_t>(rowMask | _packet.mask);
		return {_packet.row, rowMask};
	}

	PanelPacket PanelRowState::release(const PanelPacket& _packet)
	{
		if(_packet.row < g_firstRow || _packet.row > g_lastRow)
			return _packet;
		auto& rowMask = m_masks[_packet.row - g_firstRow];
		rowMask = static_cast<uint8_t>(rowMask & ~_packet.mask);
		return {_packet.row, rowMask};
	}

	uint8_t PanelRowState::mask(const uint8_t _row) const
	{
		return _row < g_firstRow || _row > g_lastRow
			? 0 : m_masks[_row - g_firstRow];
	}

	void PanelRowState::reset()
	{
		m_masks.fill(0);
	}

	namespace
	{
		constexpr bool isScanRow(const uint8_t _row)
		{
			return _row >= 0x20 && _row <= 0x26;
		}
	}

	// Packets outside the scan rows pass through unchanged, as with PanelRowState.
	PanelPacket PanelRowMixer::press(const PanelInputSource _source, const PanelPacket& _packet)
	{
		const auto own = m_sources[static_cast<size_t>(_source)].press(_packet);
		return isScanRow(_packet.row) ? combined(_packet.row) : own;
	}

	PanelPacket PanelRowMixer::release(const PanelInputSource _source, const PanelPacket& _packet)
	{
		const auto own = m_sources[static_cast<size_t>(_source)].release(_packet);
		return isScanRow(_packet.row) ? combined(_packet.row) : own;
	}

	PanelPacket PanelRowMixer::releaseRow(const PanelInputSource _source, const uint8_t _row)
	{
		auto& state = m_sources[static_cast<size_t>(_source)];
		(void)state.release({ _row, state.mask(_row) });
		return combined(_row);
	}

	void PanelRowMixer::reset(const PanelInputSource _source)
	{
		m_sources[static_cast<size_t>(_source)].reset();
	}

	uint8_t PanelRowMixer::mask(const PanelInputSource _source, const uint8_t _row) const
	{
		return m_sources[static_cast<size_t>(_source)].mask(_row);
	}

	uint8_t PanelRowMixer::mask(const uint8_t _row) const
	{
		uint8_t result = 0;
		for(const auto& source : m_sources)
			result = static_cast<uint8_t>(result | source.mask(_row));
		return result;
	}

	PanelPacket PanelRowMixer::combined(const uint8_t _row) const
	{
		return { _row, mask(_row) };
	}

	PanelInputQueue::PanelInputQueue()
	{
		for(size_t i = 0; i < m_slots.size(); ++i)
			m_slots[i].sequence.store(i, std::memory_order_relaxed);
		for(auto& row : m_recoveryRows)
			row.store(0, std::memory_order_relaxed);
	}

	bool PanelInputQueue::tryPush(const uint8_t _command, const uint8_t _argument)
	{
		ScopedInFlightProducer inFlight(m_inFlightProducers);
		const auto rowState = isRowState(_command);
		if(rowState)
			m_recoveryRows[_command - g_firstRow].store(
				_argument, std::memory_order_release);

		// Once a row packet has been rejected, stop admitting newer work ahead of
		// its recovery snapshot. Row writes coalesce to the latest complete scan
		// state; encoder pulses are best effort and may be dropped. This guarantees
		// that the finite FIFO eventually drains to the point where releases can be
		// replayed without an older queued press following them.
		if(m_recoveryAdmissionClosed.load(std::memory_order_seq_cst)
			|| (m_rowRecoveryPublication.load(std::memory_order_acquire)
				& g_recoveryPending) != 0)
		{
			m_rejectedPackets.fetch_add(1, std::memory_order_relaxed);
			if(rowState)
			{
				m_coalescedRowPackets.fetch_add(1, std::memory_order_relaxed);
				retainRowRecovery();
			}
			else
				m_droppedPulsePackets.fetch_add(1, std::memory_order_relaxed);
			return false;
		}

		if(tryPushFifo(_command, _argument))
			return true;

		m_rejectedPackets.fetch_add(1, std::memory_order_relaxed);
		if(rowState)
			retainRowRecovery();
		else
			m_droppedPulsePackets.fetch_add(1, std::memory_order_relaxed);
		return false;
	}

	bool PanelInputQueue::tryPushFifo(const uint8_t _command,
		const uint8_t _argument)
	{
		auto position = m_enqueuePosition.load(std::memory_order_relaxed);
		for(;;)
		{
			auto& slot = m_slots[position % m_slots.size()];
			const auto sequence = slot.sequence.load(std::memory_order_acquire);
			const auto difference = static_cast<std::ptrdiff_t>(sequence)
				- static_cast<std::ptrdiff_t>(position);
			if(difference == 0)
			{
				if(!m_enqueuePosition.compare_exchange_weak(position, position + 1,
					std::memory_order_relaxed))
					continue;

				// Count the claimed slot before publishing it. The consumer cannot see
				// sequence == position + 1 until this increment and packet write finish.
				// Release the counted-work wake before publishing the slot. Hardware's
				// acquire precheck can therefore skip the empty queue without a second
				// dirty flag; the slot sequence release/acquire below still protects the
				// packet itself. This mirrors Gearmulator's counted semaphore pattern.
				m_pendingPackets.fetch_add(1, std::memory_order_release);
				slot.packet = {_command, _argument};
				slot.sequence.store(position + 1, std::memory_order_release);
				return true;
			}
			if(difference < 0)
			{
				m_overflowCount.fetch_add(1, std::memory_order_relaxed);
				return false;
			}
			position = m_enqueuePosition.load(std::memory_order_relaxed);
		}
	}

	void PanelInputQueue::retainRowRecovery()
	{
		auto publication = m_rowRecoveryPublication.load(std::memory_order_relaxed);
		for(;;)
		{
			const auto next = ((publication + 2) | g_recoveryPending);
			if(m_rowRecoveryPublication.compare_exchange_weak(publication, next,
				std::memory_order_release, std::memory_order_relaxed))
				return;
		}
	}

	size_t PanelInputQueue::size() const
	{
		const auto recovery = (m_rowRecoveryPublication.load(
			std::memory_order_acquire) & g_recoveryPending) != 0;
		return (pendingPackets() + (recovery ? g_rowCount : 0)) * 2;
	}

	size_t PanelInputQueue::pendingPackets() const
	{
		return m_pendingPackets.load(std::memory_order_acquire);
	}

	size_t PanelInputQueue::overflowCount() const
	{
		return m_overflowCount.load(std::memory_order_relaxed);
	}

	PanelInputQueueStatus PanelInputQueue::status() const
	{
		PanelInputQueueStatus result;
		result.pendingPackets = pendingPackets();
		result.overflowCount = overflowCount();
		result.rejectedPackets = m_rejectedPackets.load(std::memory_order_relaxed);
		result.droppedPulsePackets =
			m_droppedPulsePackets.load(std::memory_order_relaxed);
		result.coalescedRowPackets =
			m_coalescedRowPackets.load(std::memory_order_relaxed);
		result.recoveredRowPackets =
			m_recoveredRowPackets.load(std::memory_order_relaxed);
		result.rowRecoveryPending = (m_rowRecoveryPublication.load(
			std::memory_order_acquire) & g_recoveryPending) != 0;
		return result;
	}

	size_t PanelInputQueue::drain(DrainBuffer& _destination,
		const size_t _maximumPackets)
	{
		const auto limit = std::min(_maximumPackets, _destination.size());
		size_t count = 0;
		while(count < limit)
		{
			auto& slot = m_slots[m_dequeuePosition % m_slots.size()];
			const auto sequence = slot.sequence.load(std::memory_order_acquire);
			if(sequence != m_dequeuePosition + 1)
				break;

			_destination[count++] = slot.packet;
			slot.sequence.store(m_dequeuePosition + m_slots.size(),
				std::memory_order_release);
			++m_dequeuePosition;
			m_pendingPackets.fetch_sub(1, std::memory_order_relaxed);
		}

		// The recovery snapshot must follow every packet accepted before the first
		// rejection. Close producer admission before checking for active reservations:
		// an older producer either keeps the count nonzero or completes its pending
		// publication before its seq_cst departure. Producers arriving after closure
		// coalesce into recovery instead of entering the FIFO. Six complete scan rows
		// fit in Hardware's fixed drain batch and are emitted together.
		if((m_rowRecoveryPublication.load(std::memory_order_acquire)
			& g_recoveryPending) != 0)
		{
			// Keep the gate closed across deferred drain attempts. With seq_cst gate
			// and producer-count operations, a producer that observed the old open
			// state necessarily joined the count before this closure.
			m_recoveryAdmissionClosed.store(true, std::memory_order_seq_cst);
			if(limit - count >= g_rowCount
				&& m_inFlightProducers.load(std::memory_order_seq_cst) == 0
				&& m_pendingPackets.load(std::memory_order_acquire) == 0)
			{
				auto publication = m_rowRecoveryPublication.load(
					std::memory_order_acquire);
				if((publication & g_recoveryPending) != 0)
				{
					for(size_t row = 0; row < g_rowCount; ++row)
					{
						_destination[count++] = {
							static_cast<uint8_t>(g_firstRow + row),
							m_recoveryRows[row].load(std::memory_order_acquire)};
					}
					m_recoveredRowPackets.fetch_add(g_rowCount,
						std::memory_order_relaxed);
					const auto recovered = publication & ~g_recoveryPending;
					(void)m_rowRecoveryPublication.compare_exchange_strong(
						publication, recovered, std::memory_order_acq_rel,
						std::memory_order_acquire);
				}
			}

			// A producer rejected by the closed gate may have revised recovery while
			// the snapshot was copied. Leave admission closed when that happened; the
			// next drain publishes the newer revision before accepting FIFO work.
			if((m_rowRecoveryPublication.load(std::memory_order_acquire)
				& g_recoveryPending) == 0)
				m_recoveryAdmissionClosed.store(false, std::memory_order_seq_cst);
		}
		return count;
	}
}
