#include "mdhardware.h"
#include "mdhostclock.h"
#include "mdmemorymap.h"
#include "mdrampacking.h"
#include "mdtransportpolicy.h"

#include "mdsysexautomation.h"
#include "synthLib/realtimeInstrumentation.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

#include "mdromloader.h"
#include "mdtypes.h"

#include "dsp56kEmu/jitblockinfo.h"

#if MD_TRANSPORT_DIAGNOSTICS
#define MD_TRANSPORT_RECORD(...) do { __VA_ARGS__; } while(false)
#else
#define MD_TRANSPORT_RECORD(...) do {} while(false)
#endif

namespace md
{
	// The current 40 MHz ColdFire clock is consistent with the firmware's timer
	// and UART divisors. It converts mixer-DSP execution into a UC cycle budget.

	// One codec (ESSI1) stereo frame corresponds to a fixed number of DSP1-executed cycles. The
	// firmware configures a 96-cycle base link slot; the ESSI1 divider and two stereo slots produce
	// 2304 cycles per codec frame at the 101.6064 MHz DSP clock.
	// The UC is granted g_ucClockHz/44100, about 907.03 cycles per frame.
	constexpr uint64_t g_dsp1CyclesPerEsaiFrame  = 2304;

	Rom initRom(const std::vector<uint8_t>& _romData, const std::string& _romName,
		const MachineModel _model)
	{
		if(_romData.empty())
			return RomLoader::findROM(_model);
		Rom rom(_romData, _romName);
		if(rom.isValid() && RomLoader::isAcceptedImage(rom.data(), _model))
			return rom;
		return RomLoader::findROM(_model);
	}

	uint64_t fingerprintRom(const std::vector<uint8_t>& _data)
	{
		uint64_t result = 14695981039346656037ull;
		for(const auto byte : _data)
		{
			result ^= byte;
			result *= 1099511628211ull;
		}
		return result;
	}

	dsp56k::TWord hostAudioInputSample(const synthLib::TAudioInputs& _inputs,
		const uint32_t _frames, const uint32_t _cursor, const size_t _channel)
	{
		if(_channel >= 2 || _cursor >= _frames || !_inputs[_channel])
			return 0;
		return dsp56k::sample2dsp(_inputs[_channel][_cursor]);
	}

	Hardware::Hardware(const std::vector<uint8_t>& _romData,
		const std::string& _romName, const MachineModel _model,
		const std::vector<uint8_t>& _initialPatchRam,
		std::shared_ptr<FrontPanelPublisher> _frontPanelPublisher,
		const std::vector<uint8_t>& _initialFlash,
		const std::vector<uint8_t>& _factoryFlashCache,
		const FlashSectorOverlay& _pendingFlashOverlay)
		: Hardware(_romData, _romName, _model, _initialPatchRam,
			std::move(_frontPanelPublisher), _initialFlash, _factoryFlashCache,
			_pendingFlashOverlay, {})
	{
	}

	Hardware::Hardware(const std::vector<uint8_t>& _romData, const std::string& _romName,
		const MachineModel _model, const std::vector<uint8_t>& _initialPatchRam,
		std::shared_ptr<FrontPanelPublisher> _frontPanelPublisher,
		const std::vector<uint8_t>& _initialFlash,
		const std::vector<uint8_t>& _factoryFlashCache,
		const FlashSectorOverlay& _pendingFlashOverlay,
		const std::vector<uint8_t>& _initialUserFlash)
		: m_model(_model)
		, m_rom(initRom(_romData, _romName, _model))
		, m_firmwareFingerprint(fingerprintRom(m_rom.data()))
		, m_factoryFlashInitializationExpected(_model == MachineModel::Machinedrum
			&& _initialFlash.empty() && _factoryFlashCache.empty())
		, m_uc(m_rom, m_model,
			_pendingFlashOverlay.valid ? std::vector<uint8_t>{} : _initialPatchRam,
			_initialFlash, _initialUserFlash)
		// A complete project image can boot directly without a local factory cache,
		// but it must never become the machine-local factory baseline itself.
		, m_externalInteraction(_model == MachineModel::Machinedrum
			&& !_initialFlash.empty() && _factoryFlashCache.empty()
			&& !_pendingFlashOverlay.valid)
		, m_factoryFlashReady(!_factoryFlashCache.empty())
		, m_factoryFlashPreparationReady(!_factoryFlashCache.empty()
			|| !_initialFlash.empty())
		, m_factoryFlashCache(_factoryFlashCache)
		, m_factoryFlashBaseline(_model == MachineModel::Machinedrum
			&& _factoryFlashCache.empty() ? g_romSize : 0)
		, m_pendingFlashImage(_pendingFlashOverlay.valid ? g_romSize : 0)
		, m_pendingFlashOverlay(_pendingFlashOverlay)
		, m_pendingPatchRam(_pendingFlashOverlay.valid
			? _initialPatchRam : std::vector<uint8_t>{})
		, m_pendingFlashRestoreActive(_pendingFlashOverlay.valid)
		, m_frontPanelPublisher(_frontPanelPublisher
			? std::move(_frontPanelPublisher)
			: std::make_shared<FrontPanelPublisher>())
		, m_midiSysexTransfer(g_ucClockHz)
		, m_dspMixer(*this, m_uc.getHdi08Dsp1(), 0)		// DSP1, mixer/main
		, m_dspProducer(*this, m_uc.getHdi08Dsp2(), 1)	// DSP2, producer
	{
		// Ship the validated bounded dispatcher by default while retaining the
		// established path as a field fallback and exact A/B control.
		// Host command wait skip, see skipHostCommandWait. GEARMULATOR_MM_HOST_WAIT_SKIP=0 keeps every poll.
		{
			const auto* const waitSkip = std::getenv("GEARMULATOR_MM_HOST_WAIT_SKIP");
			m_hostCommandWaitSkip = isMonomachine() && (waitSkip == nullptr || std::strcmp(waitSkip, "0") != 0);
			m_hostCommandWaitStats = std::getenv("GEARMULATOR_MM_HOST_WAIT_STATS") != nullptr;
			// Instruction runs, see runUC. GEARMULATOR_MDMM_UC_RUN=0 keeps the per-instruction path.
			const auto* const ucRun = std::getenv("GEARMULATOR_MDMM_UC_RUN");
			m_ucRun = ucRun == nullptr || std::strcmp(ucRun, "0") != 0;
			m_ucRunStats = std::getenv("GEARMULATOR_MDMM_UC_RUN_STATS") != nullptr;
		}
		const auto* const boundedJit = std::getenv("GEARMULATOR_MDMM_BOUNDED_JIT");
		m_schedBoundedJit = boundedJit == nullptr || std::strcmp(boundedJit, "0") != 0;

		if(!m_rom.isValid())
			return;
		m_uc.setMidiTransmitTap([this](const uint8_t _byte)
		{
			m_midiSysexTransfer.observeTransmitByte(_byte);
		});
		m_mdOnDemandRendezvousArmPending = !isMonomachine()
			&& m_firmwareFingerprint == g_mdOs163Fingerprint;

		// Wake the scheduler host pump when either DSP produces a host word or
		// the UC-side port state changes. The pump itself runs only on a wake
		// (see pumpDsp2HostRequest), so an idle UC step skips both drains and
		// the HREQ recomputation entirely.
		const auto wake = [this] { notifyHostPumpStateChanged(); };
		m_dspMixer.setHostPumpWakeCallback(wake);
		m_dspProducer.setHostPumpWakeCallback(wake);

		// Feed the OS's host->panel UART2 stream into the front-panel LCD/LED decoder.
		m_uc.setFrontPanel(&m_frontPanel);
		setFrontPanelPublisher(m_frontPanelPublisher);

		// Inter-DSP ESSI0 ring. Each DSP's
		// ESSI0 TX pushes its frame into the OTHER DSP's ESSI0 audio-INPUT ring (blocking
		// push_back on the deep Lock=true, 32768-frame ring); each DSP's ESSI0 RX blocks popping
		// its OWN input ring. So a consumer NEVER reads fabricated silence - it waits for the real
		// frame, keeping consumption equal to production. The input rings are prefilled
		// (writeEmptyAudioIn(64) in the Dsp constructor) so
		// neither side of the FULL-DUPLEX link blocks at startup, and execTX runs before execRX
		// each slot (esaiclock), so each DSP feeds its neighbour before it can block on its own
		// RX - no deadlock, provided the two ESSI0 clock rates match (they do: same divider config
		// on both DSPs). Codec ESSI1 RX is callback-fed and remains non-blocking:
		// out-of-block reads receive silence.
		const auto txToRx = [](const dsp56k::Audio::TxFrame& _tx, dsp56k::Audio::RxFrame& _rx)
		{
			_rx.resize(_tx.size());
			for(size_t i = 0; i < _tx.size(); ++i)
				_rx[i] = dsp56k::Audio::RxSlot{_tx[i][0]};	// the MD link carries one word per slot
		};

		// Both DSPs run on one scheduler thread, so a blocking ring push/pop
		// (which parks the calling thread until the peer thread drains/fills) would deadlock. Under
		// the scheduler the inter-DSP ESSI0 ring becomes non-blocking: drop-on-full for the producer
		// push, silence-on-empty for the consumer pop. Ordering/level correctness comes from the
		// scheduler advancing the peer before delivery and, when it lands, the hardware-true
		// skip-on-empty link RX.
		const auto pushToInput = [txToRx, this](dsp56k::Essi& _consumer,
			const uint32_t _selfDsp)
		{
			return [txToRx, this, &_consumer, _selfDsp](uint64_t& _frameIndex, const dsp56k::Audio::TxFrame& _values)
			{
				MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp].transmitFrames;);
				dsp56k::Audio::RxFrame rx;
				txToRx(_values, rx);
				auto& ring = _consumer.getAudioInputs();
				const bool mdProducerToMixer = _selfDsp == 1 && !isMonomachine();
				const bool rendezvousActiveBefore = mdProducerToMixer
					&& m_mdOnDemandRendezvousActive;
				const uint64_t flushEpochBefore = mdProducerToMixer
					? m_mdLinkFlushEpoch : 0;
					// The legacy delivery path advances the consumer (the DSP whose input ring this
					// is, index 1-_selfDsp) to the producer's current machine time BEFORE enqueueing, so
					// the frame lands at the right point in the consumer's timeline (edge-preserving,
					// no stale/early consumption). Then enqueue non-blocking (drop-on-full; the ring
					// stays shallow because the consumer was just caught up). Gated to the post-boot
					// audio phase so it can never perturb the loader handshake (see the floor const).
					// The on-demand path below deliberately pre-enqueues its wire edge.
					// A serial wire has no memory: a word
					// clocked out while the consumer's receiver is disabled is gone on real hardware.
					// Enqueueing those words instead lets the boot-era stream (producer clocking,
					// consumer still in its loader with ESSI0 RE clear) peg this ring at capacity
					// and replay stale data after the receiver starts. A serial wire has no
					// such backlog, so discard data while receive is disabled.
					if(!_consumer.hasEnabledReceivers())
					{
						MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
							.receiverDisabledDrops;);
						++_frameIndex;
						return;
					}
					// The MD link is a synchronous on-demand wire. Once the
					// request edge has been released for this DMA4 window, put
					// each fresh word on the receiver wire before advancing DSP1 to the
					// producer's timestamp. Rejected/stale callbacks still advance time but
					// never become a later wire edge.
					if(rendezvousActiveBefore)
					{
						auto& dma4 = m_dspMixer.getPeriph().getDMA();
						const bool releasedForWindow = !m_mdProducerPortCPending
							&& m_mdProducerPortCReleaseEpoch == flushEpochBefore;
						const bool dma4Active = (dma4.getDCR(4)
							& (1u << dsp56k::DmaChannel::De)) != 0;
						const bool fresh = m_dspProducer.getPeriph().getEssi0()
							.getLastTxWrittenMask() != 0;
						if(!fresh)
							MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
								.mdRendezvousRetainedDrops;);
						else if(!releasedForWindow)
							MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
								.mdRendezvousUnreleasedDrops;);
						else if(!dma4Active)
							MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
								.mdRendezvousDmaInactiveDrops;);
						else if(ring.full())
							MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
								.mdRendezvousRingFullDrops;);
						else
						{
							ring.push_back(std::move(rx));
							MD_TRANSPORT_RECORD(auto& score = m_transportScorecard.link[_selfDsp];
								++score.acceptedFrames;
								score.currentRingDepth = ring.size();
								score.maximumRingDepth = std::max(score.maximumRingDepth, ring.size()););
						}
						schedCatchUpDspToDsp(1u - _selfDsp, _selfDsp);
						++_frameIndex;
						return;
					}

					// Typed early-link-catch-up construction selects floor 0; otherwise the post-boot
					// gate is 256. Floor 0 runs consumer catch-up during the boot window.
					const uint64_t strobeEpoch = (isMonomachine() && _selfDsp == 1)
						? m_mmLinkStrobeEpoch.load(std::memory_order_acquire) : 0;
					// With an explicit floor, fire when esaiFrameIndex >= floor (floor=0 => ALWAYS,
					// including the boot window). Default keeps the strict post-boot gate (> 256).
					// Rendezvous (catch-up-before-delivery): advance the CONSUMER toward the producer's
					// shared-clock time before delivery. Left under the existing floor control - per-word
					// when the floor is 0, per-interaction when raised. The 2048-deep transport
					// below absorbs a slice's burst, so per-word catch-up is NOT required for throughput;
					// the floor controls transport fidelity versus rendezvous tightness.
					schedCatchUpDspToDsp(1u - _selfDsp, _selfDsp);

					// Consumer catch-up can open a new receive window inside this
					// already-snapshotted callback. The current word
					// belongs to the completed interval and must not enter the new window.
					if(mdProducerToMixer && !rendezvousActiveBefore
						&& m_mdOnDemandRendezvousActive)
					{
						MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
							.mdWindowOpenedDuringCatchUpDrops;);
						++_frameIndex;
						return;
					}

					// The catch-up above executes DSP1 inline. If it crossed a new PDRC
					// request, this callback's word belongs to the completed interval and
					// must not be enqueued after the request cleared the receive history.
					if(isMonomachine() && _selfDsp == 1 &&
						m_mmLinkStrobeEpoch.load(std::memory_order_acquire) != strobeEpoch)
					{
						MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
							.mmStrobeChangedDuringCatchUpDrops;);
						++_frameIndex;
						return;
					}

					// Model continuous receiver-overrun semantics on the MD
					// DSP1 link RX. Silicon holds at most ONE uncollected word (the RX register, RDF set)
					// plus the in-flight shift word; a word arriving while RDF is still set fails the
					// shift->RX transfer and is DESTROYED at arrival - the OLD word is kept, ROE is set
					// (DSP56303UM Table 7-5). Without this the ring retains a standing 1-2 word residue of
					// DSP2's idle-slot retransmits across the DMA4 window boundary. In a
					// window RDF is set and collected within the same RX tick (triggerByRequest transfers
					// synchronously), so RDF observed set here means genuinely uncollected: DMA4 unarmed.
					// Engage only after DMA4 opens the steady-state receive window so
					// bootstrap traffic retains catch-up delivery.
					// MD only: the MM's flow-controlled burst link legitimately queues between strobes.
					if(_selfDsp == 1 && !isMonomachine())
					{
						if(!m_mdLinkRoeEngaged && _consumer.isFastLinkRx() &&
							(m_dspMixer.getPeriph().getDMA().getDCR(4) & (1u << dsp56k::DmaChannel::De)))
						{
							m_mdLinkRoeEngaged = true;
						}
						if(m_mdLinkRoeEngaged && _consumer.getSR().test(dsp56k::Essi::SSISR_RDF))
						{
							_consumer.setReceiverOverrun();
							MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
								.mdReceiverOverrunDrops;);
							++_frameIndex;
							return;
						}
						// Between a receive-window flush and DSP2's first DMA-fed TX slot,
						// the scheduler may create idle retransmits of DSP2's retained register.
						// On the shared wire clock those words complete before the flush and die with
						// it; the emulated per-DSP slot grids land them as the window's head cells
						// instead. Apply the flush semantics using the ESSI's per-slot underrun status, never
						// by count; the receiver-overrun handling above already disposes the in-flight word
						// in some windows.
						// The first DMA-fed word disarms this path. This is flush disposal,
						// not an overrun.
						if(m_mdLinkAwaitFresh)
						{
							if(m_dspProducer.getPeriph().getEssi0().getLastTxWrittenMask() == 0)
							{
								MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp]
									.mdPostFlushRetainedDrops;);
								++_frameIndex;
								return;
							}
							m_mdLinkAwaitFresh = false;
						}
					}
					if(!ring.full())
					{
						ring.push_back(std::move(rx));
						MD_TRANSPORT_RECORD(auto& score = m_transportScorecard.link[_selfDsp];
							++score.acceptedFrames;
							score.currentRingDepth = ring.size();
							score.maximumRingDepth = std::max(score.maximumRingDepth, ring.size()););
					}
					else
						MD_TRANSPORT_RECORD(++m_transportScorecard.link[_selfDsp].ringFullDrops;);
				++_frameIndex;
			};
		};

		const auto blockingPop = [this](dsp56k::Essi& _self, const uint32_t _selfDsp)
		{
			return [this, &_self, _selfDsp](uint64_t& _frameIndex, dsp56k::Audio::RxFrame& _frame)
			{
				MD_TRANSPORT_RECORD(++m_transportScorecard.link[1u - _selfDsp]
					.receiveCallbacks;);
				auto& ring = _self.getAudioInputs();
					// Stall recovery: under scheduler link catch-up the consumer is
					// advanced to the producer's time before every enqueue, so this ring can only be
					// DEEP if the consumer's RX stopped clocking for a while as the wire kept running
					// (constructor prefill, receive-enable transient, or ESSI reconfiguration).
					// Real hardware loses stalled words by receiver overrun and
					// resumes at the CURRENT stream position; a deep ring instead replays the stall
					// backlog forever. Purge only well beyond normal lockstep variation.
					// A raw depth>16 check cannot tell the two apart, because the MM's flow-controlled
					// link legitimately bursts. The distinguishing behavior is that a stall residue never drains
					// (the offset is permanent), while a burst drains to empty before the next strobe.
					// So purge only when the ring's MINIMUM depth over a window of pops stays deep.
					{
						// The MD streams in word lockstep, while the MM uses flow-controlled
						// bursts. For MM,
						// purge only rings that have not been shallow for >1024 codec frames (a burst
						// is shallow again within ~1 block period; a genuine backlog is not). The
						// active MD rendezvous instead carries future edges directly and bypasses
						// this legacy purge; strict skip-on-empty RX supplies the hardware boundary.
						const bool s_immediate = !isMonomachine();
						const bool preserveRendezvousFutureEdges =
							m_mdOnDemandRendezvousActive
							&& !isMonomachine();
						const uint64_t esaiNow = m_esaiFrameIndex;
						auto& lastShallow = m_linkLastShallow[_selfDsp];
						if(ring.size() <= 16)
							lastShallow = esaiNow;
						else if(!preserveRendezvousFutureEdges
							&& (s_immediate || esaiNow - lastShallow > 1024))
						{
							MD_TRANSPORT_RECORD(m_transportScorecard.link[1u - _selfDsp]
								.stallPurgedFrames += ring.size();
								m_transportScorecard.link[1u - _selfDsp].currentRingDepth = 0;);
							while(!ring.empty())
								ring.pop_front();
							lastShallow = esaiNow;	// ring is now empty (shallow)
						}
					}
					// Non-blocking on the single scheduler thread: silence on empty rather than park.
					// Hardware-true skip-on-empty link receive replaces this with matched consumption
					// and production once the frame has landed.
					if(ring.empty())
					{
						_frame.clear();
						MD_TRANSPORT_RECORD(++m_transportScorecard.link[1u - _selfDsp].emptyReads;);
					}
					else
					{
						_frame = ring.pop_front();
						MD_TRANSPORT_RECORD(auto& score = m_transportScorecard.link[1u - _selfDsp];
							++score.poppedFrames;
							score.currentRingDepth = ring.size(););
					}
				++_frameIndex;
			};
		};

		const auto codecInput = [this](const size_t _dspIndex)
		{
			return [this, _dspIndex](uint64_t& _frameIndex,
				dsp56k::Audio::RxFrame& _frame)
			{
				RealtimeHostAudioInputQueue::Frame input{};
				auto& queue = m_hostAudioInput[_dspIndex];
				const bool hasSource = m_hostAudioInputSource[0] || m_hostAudioInputSource[1];
				if((hasSource || queue.size()!=0) && m_hostAudioInputLatencyInitialized
					&& m_schedDspOriginLatched[_dspIndex])
				{
					if(!m_hostAudioInputClockInitialized[_dspIndex]
						|| _frameIndex != m_hostAudioInputNextRxIndex[_dspIndex])
					{
						m_hostAudioInputClockOrigin[_dspIndex] = static_cast<int64_t>(schedDspFramePos(
							static_cast<uint32_t>(_dspIndex))) - static_cast<int64_t>(_frameIndex);
						m_hostAudioInputClockInitialized[_dspIndex] = true;
					}
					const auto sample = m_hostAudioInputClockOrigin[_dspIndex]
						+ static_cast<int64_t>(_frameIndex) - m_hostAudioInputLatency;
					if(!queue.readAt(sample,input) && hasSource && !queue.beforeStart(sample))
						m_hostAudioInputUnderflow[_dspIndex].fetch_add(1, std::memory_order_relaxed);
				}
				m_hostAudioInputNextRxIndex[_dspIndex] = _frameIndex + 1;
				_frame.resize(2);
				_frame[0] = dsp56k::Audio::RxSlot{input[0]};
				_frame[1] = dsp56k::Audio::RxSlot{input[1]};
				++_frameIndex;
			};
		};

		// ESSI0 inter-DSP ring, full-duplex: DSP2 TX -> DSP1 input and vice versa.
		{
			auto fwd = pushToInput(m_dspMixer.getPeriph().getEssi0(), 1);
			m_dspProducer.getPeriph().getEssi0().setWriteTxCallback(
				[this, fwd = std::move(fwd)](uint64_t& _frameIndex, const dsp56k::Audio::TxFrame& _values)
				{
					// MM PDRC strobe rendezvous: make the request/response boundary atomic in
					// emulated time. Under the coarse single-thread scheduler DSP2 can already
					// be tens of thousands of cycles ahead when DSP1 raises the request, then
					// emit retained-register underruns before its polling loop observes the new
					// level. Real DSPs observe the edge concurrently. Suppress only that
					// scheduler-created prefix; after the first DMA-fed word, normal ESSI
					// underrun/retransmit semantics apply again.
					if(isMonomachine() && m_mmLinkAwaitFresh.load(std::memory_order_acquire))
					{
						const bool dma4Active =
							(m_dspMixer.getPeriph().getDMA().getDCR(4) &
								(1u << dsp56k::DmaChannel::De)) != 0;
						const bool dma1Active =
							(m_dspProducer.getPeriph().getDMA().getDCR(1) &
								(1u << dsp56k::DmaChannel::De)) != 0;
						const auto writtenMask =
							m_dspProducer.getPeriph().getEssi0().getLastTxWrittenMask();
						if(!dma4Active || !dma1Active || writtenMask == 0)
						{
							MD_TRANSPORT_RECORD(++m_transportScorecard.link[1].transmitFrames;);
							if(!dma4Active)
								MD_TRANSPORT_RECORD(++m_transportScorecard.link[1]
									.mmMixerDmaInactiveDrops;);
							else if(!dma1Active)
								MD_TRANSPORT_RECORD(++m_transportScorecard.link[1]
									.mmProducerDmaInactiveDrops;);
							else
								MD_TRANSPORT_RECORD(++m_transportScorecard.link[1]
									.mmRetainedPrefixDrops;);
							++_frameIndex;
							return;
						}
						m_mmLinkAwaitFresh.store(false, std::memory_order_release);
					}

					fwd(_frameIndex, _values);
				});
		}
		m_dspMixer.getPeriph().getEssi0().setWriteTxCallback(pushToInput(
			m_dspProducer.getPeriph().getEssi0(), 0));
		m_dspMixer.getPeriph().getEssi0().setReadRxCallback(blockingPop(
			m_dspMixer.getPeriph().getEssi0(), 0));
		m_dspProducer.getPeriph().getEssi0().setReadRxCallback(blockingPop(
			m_dspProducer.getPeriph().getEssi0(), 1));
		// The Machinedrum codec ADC bus reaches both DSPs. DSP1 meters it; DSP2
		// consumes it directly for UW RAM recording. Each receiver gets an
		// independent copy so scheduler order cannot steal the peer's frame.
		m_dspMixer.getPeriph().getEssi1().setReadRxCallback(codecInput(0));
		// Both DSPs need the ADC stream. MM tracks 1–3 run on the producer;
		// feeding silence there left their FX THRU machines disconnected.
		m_dspProducer.getPeriph().getEssi1().setReadRxCallback(codecInput(1));

		// Each mixer ESSI1 output frame advances the codec frame counter used by
		// the audio plumbing.
		m_dspMixer.getPeriph().getEssi1().setCallback([this](dsp56k::Audio*){ onEssiCallbackMixer(); });

		// Inter-DSP clock wiring. Each DSP runs the same program, which probes its ESSI1
		// pins (Port D bits 2/3 = SC12 frame sync / SCK1 bit clock, read as GPIO) to decide
		// its role: quiet pins -> "I am the clock master" (ESSI1 TX on, internal clock),
		// running clock -> slave. On the board the mixer (DSP1) drives the codec clock and
		// the producer (DSP2) receives it, so the mixer's inputs stay quiet (nothing sets a
		// host input source -> reads 0) and the producer sees a running clock. The producer's
		// ESSI0 SC01 pin (Port C bit 1) additionally carries the link frame sync the program
		// paces itself against. Earlier firmware disassembly and timing sweeps identified
		// one edge per 147456 DSP cycles, or 128 codec-word periods. The current model
		// forwards DSP1's Port C edge below. Port D remains instruction-counter derived
		// and is evaluated in the reading DSP's execution context.
		{
			const auto& cnt = m_dspProducer.dsp().getInstructionCounter();

			m_dspProducer.getPeriph().getPortD().setHostInputSource([&cnt]() -> dsp56k::TWord
			{
				const auto c = cnt;
				dsp56k::TWord v = 0;
				if((c >> 4) & 1)		v |= (1<<3);	// SCK1: codec bit clock
				if((c / 522) & 1)		v |= (1<<2);	// SC12: codec frame sync (~1x sample rate)
				return v;
			});

			// Port C bit 1 carries block sync. Delay a transition until the mixer
			// opens its corresponding DMA receive window.
			m_dspMixer.getPeriph().getPortC().setCallbackDspWrite([this]
			{
				const dsp56k::TWord level = m_dspMixer.getPeriph().getPortC().hostRead() & (1u << 1);
				if(m_blockLink.active)
				{
					blockLinkMixerPin(level);
					return;
				}
				if(!isMonomachine() && m_mdOnDemandRendezvousActive)
				{
					const auto desiredLevel = m_mdProducerPortCPending
						? m_mdProducerPortCPendingLevel : m_mdProducerPortCVisible;
					if(level == desiredLevel)
						return;
					m_mdProducerPortCPending = true;
					m_mdProducerPortCPendingLevel = level;
					m_mdProducerPortCPendingEpoch = m_mdLinkFlushEpoch;
					return;
				}
				if(!isMonomachine())
					m_mdProducerPortCVisible = level;
				const uint32_t strobeLevel = level ? 1u : 0u;
				if(isMonomachine() && strobeLevel != m_mmLinkStrobeLevel)
				{
					m_mmLinkStrobeLevel = strobeLevel;
					const bool dma4Idle =
						(m_dspMixer.getPeriph().getDMA().getDCR(4) &
							(1u << dsp56k::DmaChannel::De)) == 0;
					const bool dma1Idle =
						(m_dspProducer.getPeriph().getDMA().getDCR(1) &
							(1u << dsp56k::DmaChannel::De)) == 0;
					if(dma4Idle && dma1Idle)
					{
						// The RX register is one word deep, not an archival FIFO.
						// Anything queued before this new request belongs to the
						// completed/idle wire interval and cannot precede DSP2's
						// response in the new DMA4 window.
						auto& ring = m_dspMixer.getPeriph().getEssi0().getAudioInputs();
						MD_TRANSPORT_RECORD(m_transportScorecard.link[1]
							.mmStrobePurgedFrames += ring.size();
							m_transportScorecard.link[1].currentRingDepth = 0;);
						while(!ring.empty())
							ring.pop_front();
						m_mmLinkAwaitFresh.store(true, std::memory_order_release);
						m_mmLinkStrobeEpoch.fetch_add(1, std::memory_order_acq_rel);
					}
				}
				if(isMonomachine() && m_mmTimedSync)
				{
					m_mmSyncEdges.emplace_back(mmProducerCycleAtMixerNow(), level);
					return;
				}
				m_dspProducer.getPeriph().getPortC().hostWrite(level);
			});
			// DSP2 paces each block on this edge (it polls PDRC until the level changes), and the controller's
			// frame commands follow DSP2's host replies. Applying the edge immediately lets DSP2 see it up to
			// about 2.8k cycles early or late depending on how the scheduler interleaves the DSPs, so DSP1's
			// voice frames occasionally land inside its trigger-read window and notes on tracks 4-6 drop.
			// DSP2 instead sees each edge once its own clock reaches the edge's time.
			// GEARMULATOR_MM_TIMED_SYNC=0 restores the immediate edge.
			if(isMonomachine())
			{
				const char* timed = std::getenv("GEARMULATOR_MM_TIMED_SYNC");
				m_mmTimedSync = timed == nullptr || std::strcmp(timed, "0") != 0;
				if(m_mmTimedSync)
				{
					m_dspProducer.getPeriph().getPortC().setHostInputSource([this]() -> dsp56k::TWord
					{
						const auto now = m_dspProducer.dsp().getCycles();
						size_t n = 0;
						while(n < m_mmSyncEdges.size() && m_mmSyncEdges[n].first <= now)
							m_mmSyncLevel = m_mmSyncEdges[n++].second;
						if(n)
							m_mmSyncEdges.erase(m_mmSyncEdges.begin(), m_mmSyncEdges.begin() + static_cast<ptrdiff_t>(n));
						if(m_mmSpinSkip)
						{
							// The level stays until the next queued edge. An edge not yet queued carries the
							// mixer's time when it writes the pin, which is not before the mixer's time now.
							uint64_t until = mmProducerCycleAtMixerNow();
							if(!m_mmSyncEdges.empty())
								until = std::min(until, m_mmSyncEdges.front().first);
							auto& dsp = m_dspProducer.dsp();
							const bool loop = dsp.getPC().toWord() == 0x195
								&& dsp.memory().get(dsp56k::MemArea_P, 0x195) == 0x044fdd
								&& dsp.memory().get(dsp56k::MemArea_P, 0x198) == 0x05a7dd;
							spinSkip(m_spinMmPin, dsp, loop ? 0x195 : ~0u, m_mmSyncLevel, until > now ? until : 0);
						}
						return m_mmSyncLevel;
					});
				}
			}
		}

		blockLinkInstall();
		mmSpinSkipInstall();
		mmBlockLinkInstall();

		MD_TRANSPORT_RECORD(m_transportScorecard.link[0].currentRingDepth =
			m_dspProducer.getPeriph().getEssi0().getAudioInputs().size();
		m_transportScorecard.link[1].currentRingDepth =
			m_dspMixer.getPeriph().getEssi0().getAudioInputs().size();
		for(auto& score : m_transportScorecard.link)
		{
			score.initialRingDepth = score.currentRingDepth;
			score.maximumRingDepth = score.currentRingDepth;
		});

		// Load SP/PC from the reset vectors before scheduled UC execution starts.
		m_uc.reset();
		m_uc.exec();	// prefetch warm-up (retires nothing; matches the synchronous harness)

	}

	void Hardware::setFrontPanelPublisher(
		std::shared_ptr<FrontPanelPublisher> _publisher)
	{
		if(!_publisher)
			_publisher = std::make_shared<FrontPanelPublisher>();
		m_frontPanelPublisher = std::move(_publisher);
		const auto panelPublisher = m_frontPanelPublisher;
		m_uc.setPanelLedTransitionCallback(
			[panelPublisher](const uint8_t _command, const uint8_t _value,
				const uint64_t _emulationCycles)
			{
				(void)panelPublisher->tryPushLedTransition(
					_command, _value, _emulationCycles);
			});
		(void)m_frontPanelPublisher->tryPublish(m_frontPanel);
	}

	Hardware::~Hardware()
	{
		mmBlockLinkReport();
		if(m_spinSkipStats)
		{
			const auto print = [](const char* _name, const SpinSkip& _s)
			{
				std::fprintf(stderr, "spin %s: pc %06x reads %llu skips %llu iterations %llu cycles %llu\n", _name, _s.pc,
					static_cast<unsigned long long>(_s.reads), static_cast<unsigned long long>(_s.skips),
					static_cast<unsigned long long>(_s.skippedIterations), static_cast<unsigned long long>(_s.skippedCycles));
			};
			print("pin", m_spinPin);
			print("dcr0", m_spinDcr0);
			print("ddr0", m_spinDdr0);
			print("mm block start", m_spinMmBlockStart);
			print("mm mixer phase", m_spinMmMixerPhase);
			print("mm producer phase", m_spinMmProducerPhase);
			print("mm pin", m_spinMmPin);
			for(auto* d : {&m_dspMixer, &m_dspProducer})
				std::fprintf(stderr, "nop loop skip: dsp skips %llu iterations %llu\n",
					static_cast<unsigned long long>(d->dsp().getNopLoopSkips()),
					static_cast<unsigned long long>(d->dsp().getNopLoopSkippedIterations()));
		}
		if(m_ucRunStats)
			std::fprintf(stderr, "uc runs: %llu runs, %llu instructions in runs, %llu ColdFire instructions in all\n",
				static_cast<unsigned long long>(m_ucRuns), static_cast<unsigned long long>(m_ucRunInstructions),
				static_cast<unsigned long long>(m_ucInstructionCount));
		if(m_hostCommandWaitStats)
			std::fprintf(stderr, "host command wait skip: %llu skips, %llu iterations, %llu ColdFire instructions in all\n",
				static_cast<unsigned long long>(m_hostCommandWaitSkips),
				static_cast<unsigned long long>(m_hostCommandWaitSkippedIterations),
				static_cast<unsigned long long>(m_ucInstructionCount));
		m_uc.setMidiTransmitTap({});
	}

	bool Hardware::isValid() const
	{
		return m_rom.isValid()
			&& !m_pendingFlashRestoreFailed.load(std::memory_order_acquire);
	}

	std::vector<uint8_t> Hardware::copyPatchRam() const
	{
		std::lock_guard lock(m_factoryFlashMutex);
		return m_pendingFlashOverlay.valid ? m_pendingPatchRam : m_uc.copyPatchRam();
	}

	void Hardware::advanceFactoryFlashCapture()
	{
		if(m_model != MachineModel::Machinedrum
			|| m_factoryFlashReady.load(std::memory_order_acquire)
			|| m_pendingFlashRestoreFailed.load(std::memory_order_acquire))
			return;

		constexpr uint64_t minimumAge = g_ucClockHz * 10;
		constexpr uint64_t quietPeriod = g_ucClockHz * 2;
		const bool preparationReady = m_uc.flashDirty()
			&& m_uc.getCycles() >= minimumAge
			&& m_uc.flashIdleCycles() >= quietPeriod;
		if(preparationReady)
			m_factoryFlashPreparationReady.store(true, std::memory_order_release);

		// Interaction makes this boot unsuitable as a reusable machine-local
		// baseline, but it must not strand the firmware at PLEASE REBOOT. The
		// processor can still reboot from the complete project-owned flash image.
		if(m_externalInteraction.load(std::memory_order_acquire))
			return;

		constexpr size_t sliceSize = g_uwFlashSectorSize;
		if(!m_factoryFlashCaptureComplete)
		{
			if(!preparationReady)
			{
				m_factoryFlashCaptureOffset = 0;
				m_factoryFlashCaptureFingerprint = 14695981039346656037ull;
				return;
			}

			const auto remaining = m_factoryFlashBaseline.size()
				- m_factoryFlashCaptureOffset;
			const auto count = std::min(sliceSize, remaining);
			auto* const destination = m_factoryFlashBaseline.data()
				+ m_factoryFlashCaptureOffset;
			if(!m_uc.copyFlashDataRangeRealtime(destination,
				m_factoryFlashCaptureOffset, count))
				return;
			if(m_pendingFlashOverlay.valid)
				std::copy_n(destination, count, m_pendingFlashImage.begin()
					+ m_factoryFlashCaptureOffset);
			for(size_t i = 0; i < count; ++i)
			{
				m_factoryFlashCaptureFingerprint ^= destination[i];
				m_factoryFlashCaptureFingerprint *= 1099511628211ull;
			}
			m_factoryFlashCaptureOffset += count;
			if(m_factoryFlashCaptureOffset != m_factoryFlashBaseline.size())
				return;
			m_factoryFlashCaptureComplete = true;

			if(m_pendingFlashOverlay.valid
				&& m_pendingFlashOverlay.baselineFingerprint
					!= m_factoryFlashCaptureFingerprint
				&& m_pendingFlashOverlay.baselineFingerprint != fingerprintRom(m_rom.data()))
			{
				m_pendingFlashRestoreFailed.store(true, std::memory_order_release);
				m_pendingFlashRestoreActive.store(false, std::memory_order_release);
				m_externalInteraction.store(true, std::memory_order_relaxed);
				std::fprintf(stderr,
					"[MD] project flash does not match the initialized factory baseline\n");
				return;
			}
		}

		if(!m_pendingFlashOverlay.valid)
		{
			m_factoryFlashReady.store(true, std::memory_order_release);
			return;
		}

		if(m_pendingFlashSectorIndex < m_pendingFlashOverlay.sectors.size())
		{
			const auto index = m_pendingFlashSectorIndex++;
			const auto destination = static_cast<size_t>(
				m_pendingFlashOverlay.sectors[index]) * g_uwFlashSectorSize;
			const auto source = index * static_cast<size_t>(g_uwFlashSectorSize);
			std::copy_n(m_pendingFlashOverlay.data.data() + source,
				g_uwFlashSectorSize, m_pendingFlashImage.begin() + destination);
			return;
		}

		// Host snapshots hold this mutex while selecting pending or published state.
		// Never make the scheduler wait for one; retry at the next callback instead.
		std::unique_lock stateLock(m_factoryFlashMutex, std::try_to_lock);
		if(!stateLock.owns_lock())
			return;
		const auto publishResult = m_uc.publishStateImagesRealtime(
			m_pendingFlashImage, m_pendingPatchRam,
			!m_pendingFlashOverlay.data.empty());
		if(publishResult == Microcontroller::StateImagePublishResult::Busy)
			return;
		if(publishResult != Microcontroller::StateImagePublishResult::Published)
		{
			m_pendingFlashRestoreFailed.store(true, std::memory_order_release);
			m_pendingFlashRestoreActive.store(false, std::memory_order_release);
			m_externalInteraction.store(true, std::memory_order_relaxed);
			return;
		}

		// Retain the backing allocations until Hardware destruction; releasing a
		// multi-megabyte overlay or patch image here would move allocator work back
		// onto the audio callback we just made bounded.
		m_pendingFlashOverlay.valid = false;
		m_pendingFlashRestoreActive.store(false, std::memory_order_release);
		m_externalInteraction.store(true, std::memory_order_relaxed);
		m_factoryFlashReady.store(true, std::memory_order_release);
	}

	bool Hardware::factoryFlashCacheReady()
	{
		return m_factoryFlashReady.load(std::memory_order_acquire);
	}

	bool Hardware::copyFactoryFlashBaseline(std::vector<uint8_t>& _baseline)
	{
		FactoryFlashSnapshot snapshot;
		if(!copyFactoryFlashSnapshot(snapshot))
			return false;
		if(!snapshot.baseline.empty())
		{
			_baseline = std::move(snapshot.baseline);
			return true;
		}
		return decodeFactoryFlashCache(_baseline, snapshot.cache, m_rom.data());
	}

	std::vector<uint8_t> Hardware::copyFactoryFlashCache()
	{
		FactoryFlashSnapshot snapshot;
		if(!copyFactoryFlashSnapshot(snapshot))
			return {};
		if(snapshot.cache.empty()
			&& !encodeFactoryFlashCache(snapshot.cache,
				snapshot.baseline, m_rom.data()))
			return {};
		return snapshot.cache;
	}

	bool Hardware::copyFactoryFlashSnapshot(FactoryFlashSnapshot& _snapshot) const
	{
		_snapshot = {};
		if(!m_factoryFlashReady.load(std::memory_order_acquire))
			return false;
		std::lock_guard lock(m_factoryFlashMutex);
		_snapshot.cache = m_factoryFlashCache;
		if(_snapshot.cache.empty())
			_snapshot.baseline = m_factoryFlashBaseline;
		return !_snapshot.cache.empty() || !_snapshot.baseline.empty();
	}

	bool Hardware::copyPendingFlashOverlay(FlashSectorOverlay& _overlay) const
	{
		std::lock_guard lock(m_factoryFlashMutex);
		if(!m_pendingFlashOverlay.valid)
			return false;
		_overlay = m_pendingFlashOverlay;
		return true;
	}

	bool Hardware::replaceFactoryFlashCache(const std::vector<uint8_t>& _cache)
	{
		std::vector<uint8_t> ignored;
		if(_cache.empty() || !decodeFactoryFlashCache(ignored, _cache, m_rom.data()))
			return false;
		std::lock_guard lock(m_factoryFlashMutex);
		m_factoryFlashCache = _cache;
		m_factoryFlashBaseline.clear();
		m_factoryFlashReady.store(true, std::memory_order_release);
		return true;
	}

	bool Hardware::isPlusDriveConnected() const
	{
		return m_uc.getSim().getPlusDrive().enabled();
	}

	std::vector<uint8_t> Hardware::copyPlusDriveData() const
	{
		return m_plusDrivePresent ? m_uc.copyPlusDriveData() : std::vector<uint8_t>{};
	}

	bool Hardware::installPlusDrive(const std::vector<uint8_t>& _data, const bool _dirty)
	{
		if(m_model != MachineModel::Machinedrum || _data.empty()
			|| !m_uc.replacePlusDriveData(_data, _dirty))
			return false;
		m_plusDrivePresent = true;
		updatePlusDriveConnection();
		return true;
	}

	void Hardware::exchangePlusDriveState(Hardware& _other)
	{
		if(this == &_other)
			return;
		m_uc.getSim().getPlusDrive().exchangeStorage(_other.m_uc.getSim().getPlusDrive());
		std::swap(m_plusDrivePresent, _other.m_plusDrivePresent);
		updatePlusDriveConnection();
		_other.updatePlusDriveConnection();
	}

	void Hardware::updatePlusDriveConnection()
	{
		m_uc.getSim().setPlusDriveEnabled(m_plusDrivePresent
			&& m_model == MachineModel::Machinedrum
			&& !m_factoryFlashInitializationExpected);
	}

	bool Hardware::exchangePersistentFlashState(Hardware& _other)
	{
		if(this == &_other)
			return true;
		if(m_model != MachineModel::Machinedrum || m_model != _other.m_model
			|| m_firmwareFingerprint != _other.m_firmwareFingerprint)
			return false;
		if(!m_uc.exchangeFlashState(_other.m_uc))
			return false;

		std::scoped_lock lock(m_factoryFlashMutex, _other.m_factoryFlashMutex);
		m_factoryFlashCache.swap(_other.m_factoryFlashCache);
		m_factoryFlashBaseline.swap(_other.m_factoryFlashBaseline);
		std::swap(m_factoryFlashInitializationExpected,
			_other.m_factoryFlashInitializationExpected);
		updatePlusDriveConnection();
		_other.updatePlusDriveConnection();
		std::swap(m_factoryFlashCaptureOffset,
			_other.m_factoryFlashCaptureOffset);
		std::swap(m_factoryFlashCaptureFingerprint,
			_other.m_factoryFlashCaptureFingerprint);
		std::swap(m_factoryFlashCaptureComplete,
			_other.m_factoryFlashCaptureComplete);

		const auto exchangeAtomic = [](auto& _left, auto& _right)
		{
			const auto left = _left.load(std::memory_order_acquire);
			const auto right = _right.load(std::memory_order_acquire);
			_left.store(right, std::memory_order_release);
			_right.store(left, std::memory_order_release);
		};
		exchangeAtomic(m_externalInteraction, _other.m_externalInteraction);
		exchangeAtomic(m_factoryFlashReady, _other.m_factoryFlashReady);
		exchangeAtomic(m_factoryFlashPreparationReady,
			_other.m_factoryFlashPreparationReady);
		return true;
	}

	void Hardware::registerExternalInteraction()
	{
		// Pending project data must be installed before external traffic can make
		// the freshly initialized flash authoritative. This path is called from
		// real-time MIDI ingress and therefore remains lock-free and bounded.
		if(!m_pendingFlashRestoreActive.load(std::memory_order_acquire))
			m_externalInteraction.store(true, std::memory_order_relaxed);
	}

	void Hardware::disqualifyFactoryFlashCache()
	{
		registerExternalInteraction();
	}

	TransportScorecard Hardware::getTransportScorecard() noexcept
	{
#if MD_TRANSPORT_DIAGNOSTICS
		auto result = m_transportScorecard;
		// Sample the actual queues, independently of the recording counters, so
		// queue-conservation checks can detect an unaccounted mutation.
		result.link[0].currentRingDepth =
			m_dspProducer.getPeriph().getEssi0().getAudioInputs().size();
		result.link[1].currentRingDepth =
			m_dspMixer.getPeriph().getEssi0().getAudioInputs().size();
		result.mdRendezvousActive = m_mdOnDemandRendezvousActive;
		result.mdPortCEdgePending = m_mdProducerPortCPending;
		result.mdFlushEpoch = m_mdLinkFlushEpoch;
		result.mdPortCReleaseEpoch = m_mdProducerPortCReleaseEpoch;
		result.mmAwaitingFreshResponse =
			m_mmLinkAwaitFresh.load(std::memory_order_relaxed);
		result.mmStrobeEpoch = m_mmLinkStrobeEpoch.load(std::memory_order_relaxed);
		return result;
#else
		return {};
#endif
	}

	void Hardware::recordInlineHdi08Run(const uint32_t _dspIndex,
		const uint64_t _startCycle, const uint64_t _clampCycle,
		const bool _workComplete) noexcept
	{
#if MD_TRANSPORT_DIAGNOSTICS
		auto& score = m_transportScorecard.inlineHdi08[_dspIndex & 1];
		const auto endCycle = (_dspIndex & 1) == 0
			? m_dspMixer.dsp().getCycles() : m_dspProducer.dsp().getCycles();
		const auto requested = _clampCycle - _startCycle;
		const auto executed = endCycle - _startCycle;
		++score.calls;
		score.requestedCycles += requested;
		score.executedCycles += executed;
		score.maximumRequestedCycles = std::max(
			score.maximumRequestedCycles, requested);
		score.maximumExecutedCycles = std::max(
			score.maximumExecutedCycles, executed);
		if(_workComplete)
			++score.reachedTarget;
		else if(endCycle >= _clampCycle)
			++score.hitClamp;
		else
			++score.unexpectedShort;
#else
		(void)_dspIndex;
		(void)_startCycle;
		(void)_clampCycle;
		(void)_workComplete;
#endif
	}

	void Hardware::recordMdLinkPurge(const size_t _purgedFrames, const uint32_t _direction) noexcept
	{
		MD_TRANSPORT_RECORD(auto& score = m_transportScorecard.link[_direction & 1];
			score.mdWindowPurgedFrames += _purgedFrames;
			score.currentRingDepth -= std::min(score.currentRingDepth, _purgedFrames););
		(void)_purgedFrames;
		(void)_direction;
	}

	void Hardware::mdLinkWindowFlushed()
	{
		if(m_blockLink.active)
			return;		// the serial path's receive window bookkeeping, the block link has no window to flush
		if(!m_mdLinkRoeEngaged)
			return;
		++m_mdLinkFlushEpoch;

		if(m_mdOnDemandRendezvousArmPending)
		{
			auto& producerEssi = m_dspProducer.getPeriph().getEssi0();
			auto& mixerEssi = m_dspMixer.getPeriph().getEssi0();
			auto& dma4 = m_dspMixer.getPeriph().getDMA();
			const bool producerOnDemand = producerEssi.getCRB().test(
				dsp56k::Essi::RegCRBbits::CRB_MOD)
				&& producerEssi.getTxWordCount() == 0;
			const bool mixerReady = mixerEssi.isFastLinkRx();
			const bool dma4Idle = (dma4.getDCR(4)
				& (1u << dsp56k::DmaChannel::De)) == 0;
			if(producerOnDemand && mixerReady && dma4Idle)
			{
				m_mdOnDemandRendezvousArmPending = false;
				m_mdOnDemandRendezvousActive = true;
				m_mdProducerPortCPending = false;
				m_mdProducerPortCReleaseEpoch = 0;
				m_dspProducer.getPeriph().getPortC().setHostInputSource([this]()
					-> dsp56k::TWord
				{
					if(m_mdProducerPortCPending)
					{
						auto& activeDma4 = m_dspMixer.getPeriph().getDMA();
						if((activeDma4.getDCR(4)
							& (1u << dsp56k::DmaChannel::De)) != 0)
						{
							m_mdProducerPortCVisible = m_mdProducerPortCPendingLevel;
							m_mdProducerPortCPending = false;
							m_mdProducerPortCReleaseEpoch =
								m_mdProducerPortCPendingEpoch;
						}
					}
					return m_mdProducerPortCVisible;
				});
				producerEssi.setOnDemandTxWireSemantics(true);
				mixerEssi.setOnDemandRxWireSemantics(true);
				// Both directions share the same on-demand serial protocol: only
				// fresh TX words form receive edges, and a complete burst must
				// survive the legacy queue cleanup.
				mixerEssi.setOnDemandTxWireSemantics(true);
				producerEssi.setOnDemandRxWireSemantics(true);
				producerEssi.setPendingReceiveDmaOnEnable(true);
				// Retained idle words used to keep the peer's scheduler clock
				// coupled. Preserve that clock rendezvous without inventing RX
				// data; otherwise coarse slices can slip a 32-sample block.
				mixerEssi.setOnDemandTxIdleCallback([this]
				{
					schedCatchUpDspToDsp(1, 0);
				});
				m_mdLinkAwaitFresh = false;
			}
		}
		else if(m_mdOnDemandRendezvousActive)
		{
			// A request must have been observed before the next receive window.
			// Discarding an unexpectedly unreleased pin prevents a stale edge from
			// being promoted into the new DMA4 window.
			m_mdProducerPortCPending = false;
		}

		if(m_mdOnDemandRendezvousActive)
			return;
		m_mdLinkAwaitFresh = true;
	}

	bool Hardware::trySendPanelEvent(const uint8_t _cmd, const uint8_t _arg)
	{
		registerExternalInteraction();
		return m_panelIn.tryPush(_cmd, _arg);
	}

	size_t Hardware::getPendingPanelInputBytes() const
	{
		return m_panelIn.size();
	}

	size_t Hardware::getPanelInputOverflowCount() const
	{
		return m_panelIn.overflowCount();
	}

	PanelInputQueueStatus Hardware::getPanelInputStatus() const
	{
		return m_panelIn.status();
	}

	void Hardware::processUC()
	{
		// Deliver queued panel input to firmware over UART2 RX. The existing
		// release/acquire pending count is a counted-work wake, not a second dirty
		// bit: a racing producer can make us defer once, but the count cannot clear
		// until this single consumer drains the published packet.
		// Do not let input mutate the bootstrap machine and then disappear when the
		// coherent project images are published. Queues remain intact until restore.
		// Quiet lane. Panel input, host MIDI, a SysEx transfer and a project restore all start on
		// another thread, so polling them before every instruction only bounds how late a racing
		// producer is seen. Once a full pass found all of them idle, the next few instructions
		// keep only what this thread itself can change: a scheduled MIDI event coming due and
		// the DSP host pump. Each UC slice starts with a full pass.
		if(m_ucQuietSteps && !m_scheduledMidi.ready(m_schedUcCyclesDone))
		{
			--m_ucQuietSteps;
			if(!isMonomachine()
				|| m_schedulerHostPumpDirty.load(std::memory_order_acquire)
				|| m_dspMixer.hasDeferredHostRx() || m_dspProducer.hasDeferredHostRx())
				pumpDsp2HostRequest();
			const auto quietCycles = m_uc.exec();
			m_ucLastInstructionCycles = quietCycles;
			++m_ucInstructionCount;
			m_schedUcCyclesDone += quietCycles;
			return;
		}
		m_ucQuietSteps = 0;

		const bool projectRestorePending =
			m_pendingFlashRestoreActive.load(std::memory_order_acquire);
		if(!projectRestorePending)
			pumpScheduledMidi();
		if(!projectRestorePending && m_panelIn.hasPending())
		{
			PanelInputQueue::DrainBuffer panelInput;
			const auto availablePackets = m_uc.availablePanelRxBytes() / 2;
			const auto panelInputCount = m_panelIn.drain(panelInput, availablePackets);
			for(size_t i = 0; i < panelInputCount; ++i)
			{
				const auto& packet = panelInput[i];
				// This thread is the only Sim UART producer, and drain was capped to the
				// space sampled above, so both bytes are guaranteed to fit together.
				m_uc.queuePanelRx(packet.row);
				m_uc.queuePanelRx(packet.mask);
				synthLib::RealtimeInstrumentation::recordCurrentPanelDelivery(
					static_cast<uint32_t>(getModel()), packet.row, packet.mask);
			}
		}

		// Avoid entering MIDI arbitration when every source is idle; a producer
		// racing this observation is visible at the next instruction boundary.
		if(!projectRestorePending && (m_midiSysexTransfer.ownsMidiWire()
			|| m_midiInByteCursor != 0
			|| !m_midiIn.empty()
			|| m_realtimeMidiIn.size() != 0))
			pumpMidiIngress();

		// Drive DSP2's HI08 HREQ into the ColdFire external IRQ4 BEFORE stepping the CPU, so the
		// interrupt this pump raises is visible to the instruction m_uc.exec() runs (SIM interrupts
		// are injected inside exec()). See pumpDsp2HostRequest.
		if(!isMonomachine()
			|| m_schedulerHostPumpDirty.load(std::memory_order_acquire)
			|| m_dspMixer.hasDeferredHostRx() || m_dspProducer.hasDeferredHostRx())
			pumpDsp2HostRequest();

		const auto deltaCycles = m_uc.exec();
		m_ucLastInstructionCycles = deltaCycles;
		++m_ucInstructionCount;
		if(!projectRestorePending && m_midiSysexTransfer.ownsMidiWire())
			m_midiSysexTransfer.service(deltaCycles,
				m_midiInByteCursor == 0
					&& m_realtimeMidiIn.sizeBefore(
						m_midiSysexTransfer.realtimeWriteBoundary()) == 0,
				m_uc);

		m_schedUcCyclesDone += deltaCycles;

		constexpr uint32_t quietSteps = 15;
		if(!projectRestorePending && !m_panelIn.hasPending()
			&& !m_midiSysexTransfer.ownsMidiWire() && m_midiInByteCursor == 0
			&& m_midiIn.empty() && m_realtimeMidiIn.size() == 0)
			m_ucQuietSteps = quietSteps;
	}

	void Hardware::pumpDsp2HostRequest()
	{
		// The settled path executes millions of ColdFire instructions between meaningful
		// host-port edges. Keep that overwhelmingly common clean check read-only; reserve the
		// cache-line-writing RMW for a producer/consumer/ICR wake. A wake racing the exchange
		// remains set for the next instruction, so no event can be lost.
		// Advancing CPU time can make a reserved word visible even without
		// another peripheral edge. Keep pumping until it reaches its deadline.
		const bool deferred = m_dspMixer.hasDeferredHostRx()
			|| m_dspProducer.hasDeferredHostRx();
		if(!m_schedulerHostPumpDirty.load(std::memory_order_acquire) && !deferred)
			return;
		if(!m_schedulerHostPumpDirty.exchange(false, std::memory_order_acq_rel) && !deferred)
			return;

		// DSP2's HI08 receive request drives ColdFire IRQ4. Monomachine uses
		// the hardware RXDF latch. Waiting for three queued words spans two of
		// its block notifications instead of requesting service for the first word.
		const auto policy = transportPolicy(m_model);

		// Drain both DSP transmit paths continuously; only the HREQ-to-IRQ4 wire
		// is DSP2-specific. Drain the mixer path as well so its transmit
		// register cannot remain full.
		uint32_t mixerMoved = 0;
		if(m_dspMixer.booted())
			mixerMoved = m_dspMixer.pumpHostRx(policy.hostReceiveQueueCapacityWords);

		if(!m_dspProducer.booted())
			return;	// pre-boot: DSP2 is not producing; IRQ4 stays deasserted (reset default)

		const uint32_t producerMoved = m_dspProducer.pumpHostRx(
			policy.hostReceiveQueueCapacityWords);

		auto& hdi = m_uc.getHdi08Dsp2();
		const bool rreq = (hdi.icr() & mc68k::Hdi08::Rreq) != 0;	// ColdFire enabled receive requests
		const bool hreq = rreq && hdi.hostRxWordsAvailable()
			>= policy.hostReceiveIrqMinWords;
		(void)mixerMoved;
		(void)producerMoved;
		m_uc.getSim().setExternalIrq4(hreq);
	}

	void Hardware::notifyHostPumpStateChanged()
	{
		m_schedulerHostPumpDirty.store(true, std::memory_order_release);
	}

	void Hardware::onEssiCallbackMixer()
	{
		++m_esaiFrameIndex;

		// The callback runs inside the mixer on the scheduler thread. Drain the
		// codec ring immediately so its blocking producer can never park that thread.
		schedDrainCodecOutput();
	}

	void Hardware::ensureBufferSize(const uint32_t _frames)
	{
		for(auto& audioOutput : m_audioOutputs)
		{
			if(audioOutput.size() < _frames)
				audioOutput.resize(_frames, 0);
		}
	}

	void Hardware::setHostAudioInputLatency(const uint32_t _latency)
	{
		const auto latency = static_cast<uint32_t>(std::min<uint64_t>(
			uint64_t{_latency} + g_hostAudioInputSafetyFrames, RealtimeHostAudioInputQueue::capacity()));
		if(m_hostAudioInputLatencyInitialized && latency == m_hostAudioInputLatency)
			return;

		const size_t receiverCount = m_hostAudioInput.size();
		for(size_t receiver = 0; receiver < receiverCount; ++receiver)
		{
			m_hostAudioInput[receiver].reset(static_cast<int64_t>(m_schedFramesTotal));
			m_hostAudioInputClockInitialized[receiver] = false;
		}
		m_hostAudioInputLatency = latency;
		m_hostAudioInputLatencyInitialized = true;
	}

	void Hardware::queueHostAudioInput(const uint32_t _frames)
	{
		// Disconnected host buses supply known silence. Preserve any delayed tail,
		// then let the ADC callback synthesize zero without queuing zero frames.
		if(!m_hostAudioInputSource[0] && !m_hostAudioInputSource[1])
		{
			m_hostAudioInputSourceCursor += _frames;
			return;
		}
		const size_t receiverCount = m_hostAudioInput.size();
		for(size_t receiver = 0; receiver < receiverCount; ++receiver)
		{
			const auto dropped = m_hostAudioInput[receiver].append(m_hostAudioInputSource,
				m_hostAudioInputSourceFrames, m_hostAudioInputSourceCursor,
				_frames, static_cast<int64_t>(m_schedFramesTotal));
			if(dropped)
				m_hostAudioInputOverflow[receiver].fetch_add(dropped, std::memory_order_relaxed);
		}
		m_hostAudioInputSourceCursor += _frames;
	}

	void Hardware::processAudio(const uint32_t _frames, const uint32_t _latency)
	{
		m_midiOutputNativeOrigin.store(static_cast<uint64_t>(m_schedFramesTotal), std::memory_order_relaxed);
		ensureBufferSize(_frames);
		setHostAudioInputLatency(_latency);

		// During a real host callback retain the frames that the scheduler drains
		// immediately, then copy them into the plug-in's six output channels.
		for(auto& output : m_audioOutputs)
			std::fill_n(output.data(), _frames, dsp56k::TWord(0));

		m_schedHostAudioActive = true;
		const auto result = renderHostAudio(m_schedHostAudio, m_audioOutputs, _frames, m_schedHostAudioStream,
			[this](const uint32_t _chunk)
			{
				queueHostAudioInput(_chunk);
				advance(_chunk);
			});
		m_schedHostAudioActive = false;

		// The queue keeps its cushion and a small surplus to maintain codec continuity, but stale output
		// never accumulates beyond one current host block or the spare frames (mdhostaudioqueue.h).
		if(result.trimmed)
			m_schedHostAudioOverflow.fetch_add(result.trimmed, std::memory_order_relaxed);
		if(result.missing)
			m_schedHostAudioUnderflow.fetch_add(result.missing, std::memory_order_relaxed);
	}

	void Hardware::processAudio(const synthLib::TAudioOutputs& _outputs, const uint32_t _frames, const uint32_t _latency)
	{
		processAudio(_frames, _latency);

		for(uint32_t ch = 0; ch < m_audioOutputs.size(); ++ch)
		{
			if(!_outputs[ch])
				continue;
			for(uint32_t i = 0; i < _frames; ++i)
				_outputs[ch][i] = dsp56k::dsp2sample<float>(m_audioOutputs[ch][i]);
		}
	}

	void Hardware::processAudio(const synthLib::TAudioInputs& _inputs,
		const synthLib::TAudioOutputs& _outputs, const uint32_t _frames,
		const uint32_t _latency)
	{
		m_hostAudioInputSource = _inputs;
		m_hostAudioInputSourceFrames = _frames;
		m_hostAudioInputSourceCursor = 0;
		processAudio(_outputs, _frames, _latency);
		m_hostAudioInputSource.fill(nullptr);
		m_hostAudioInputSourceFrames = 0;
		m_hostAudioInputSourceCursor = 0;
	}

	// -------------------------------------------------------------------------------------------
	// The deterministic interleave scheduler advances the whole machine by
	// _machineFrames codec frames of shared machine time, on the caller's thread, with no background
	// threads. It maintains a machine clock in codec frames and, in an event-driven loop, repeatedly
	// steps whichever component (UC / DSP1 / DSP2) is furthest BEHIND the clock forward by a bounded
	// background quantum. Fine-grained UC<->DSP synchronization happens at each HI08 access. Rates are
	// exact: one frame = g_dsp1CyclesPerEsaiFrame (2304) DSP cycles = g_ucClockHz/g_samplerate UC
	// cycles. The scheduler uses the model-specific transport policy below.
	// -------------------------------------------------------------------------------------------
	namespace
	{
		double schedQuantumFrames(const MachineModel _model)
		{
			const double us = transportPolicy(_model).backgroundQuantumMicroseconds;
			return us * static_cast<double>(g_samplerate) / 1.0e6;				// -> codec frames
		}

		uint64_t schedClampCycles(const MachineModel _model)
		{
			return transportPolicy(_model).catchUpMaxDspCycles;
		}

		double schedUcCyclesPerFrame()
		{
			return static_cast<double>(g_ucClockHz) / static_cast<double>(g_samplerate);
		}

	}


	uint64_t Hardware::mmProducerCycleAtMixerNow()
	{
		// DSP1's current machine time expressed on DSP2's cycle counter (the mapping schedCatchUpDspToDsp uses).
		if(!m_schedDspOriginLatched[0] || !m_schedDspOriginLatched[1])
			return m_dspProducer.dsp().getCycles();
		const double deltaFrames = schedDspFramePos(0) - m_schedDspOriginFrame[1];
		if(deltaFrames <= 0.0)
			return m_dspProducer.dsp().getCycles();
		return m_schedDspOriginCycles[1] + static_cast<uint64_t>(deltaFrames * static_cast<double>(g_dsp1CyclesPerEsaiFrame));
	}
	double Hardware::schedDspFramePos(const uint32_t _dspIndex)
	{
		auto& d = (_dspIndex == 0) ? m_dspMixer : m_dspProducer;
		const uint64_t cyc = d.dsp().getCycles() - m_schedDspOriginCycles[_dspIndex];
		return m_schedDspOriginFrame[_dspIndex] + static_cast<double>(cyc) / static_cast<double>(g_dsp1CyclesPerEsaiFrame);
	}

	void Hardware::schedDrainCodecOutput()
	{
		// Pop everything the mixer (DSP1) ESSI1 TX produced so its blocking push
		// can never park the single scheduler thread.
		auto& out = m_dspMixer.getPeriph().getEssi1().getAudioOutputs();
		while(!out.empty())
		{
			auto frame = out.pop_front();


			if(m_schedHostAudioActive)
			{
				const bool dropped = m_schedHostAudio.emplace(
					[&frame](RealtimeHostAudioQueue::Frame& _hostFrame)
				{
					mapCodecOutputFrame(_hostFrame, frame);
				});
				if(dropped)
					m_schedHostAudioOverflow.fetch_add(1, std::memory_order_relaxed);
			}
			else if(m_schedHostAudioStream.state != HostAudioOutputStream::State::Stopped || !m_schedHostAudio.empty())
			{
				// The machine runs without a host block to fill (advance() on its own): this frame is lost, and
				// what is still queued is older than the gap. The next host block starts the stream again.
				m_schedHostAudio.clear();
				m_schedHostAudioStream = {};
			}
		}
	}

	bool Hardware::schedStep()
	{
		blockLinkSchedulerStep();

		const double ucPerFrame   = schedUcCyclesPerFrame();
		const double quantumFrames= m_blockLink.active ? m_blockLink.quantumFrames : schedQuantumFrames(m_model);
		const uint64_t clampCycles= schedClampCycles(m_model);
		const double target       = m_schedFramesTotal;

		const double ucPos = static_cast<double>(m_schedUcCyclesDone) / ucPerFrame;

		// Latch the rate-lock origin of any DSP that just became runnable (boot finished during a UC
		// step): it starts "now" (the current UC machine-time), its cycle counter ~0. From here its
		// machine-frame position tracks 2304 executed cycles per frame.
		for(uint32_t i = 0; i < 2; ++i)
		{
			auto& d = (i == 0) ? m_dspMixer : m_dspProducer;
			if(!m_schedDspOriginLatched[i] && d.booted())
			{
				m_schedDspOriginLatched[i]  = true;
				m_schedDspOriginFrame[i]    = ucPos;
				m_schedDspOriginUcCycles[i]= m_schedUcCyclesDone;
				m_schedDspOriginCycles[i]   = d.dsp().getCycles();
			}
		}
		// A DSP that is not yet runnable is parked at the target so it is never chosen as the laggard.
		double dsp1Pos = m_schedDspOriginLatched[0] ? schedDspFramePos(0) : target;
		double dsp2Pos = m_schedDspOriginLatched[1] ? schedDspFramePos(1) : target;

		// MM host traffic is a flow-controlled lossless stream. Park a backlogged
		// DSP slice until the UC drains below
		// the threshold; a release clamp bounds the stall so a non-draining UC phase cannot
		// starve the codec. MD path untouched.
		const bool s_mmBackpressure = isMonomachine();
		if(s_mmBackpressure)
		{
			const auto policy = transportPolicy(m_model);
			for(uint32_t i = 0; i < 2; ++i)
			{
				auto& d = (i == 0) ? m_dspMixer : m_dspProducer;
				double& pos = (i == 0) ? dsp1Pos : dsp2Pos;
				if(!m_schedDspOriginLatched[i] || !d.booted()
					|| d.hostTxBacklog() <= policy.hostTransmitBackpressureThresholdWords)
				{
					m_mmBpSinceUcCycles[i] = 0;
					continue;
				}
				if(!m_mmBpSinceUcCycles[i])
					m_mmBpSinceUcCycles[i] = m_schedUcCyclesDone + 1;	// +1: 0 means "not stalled"
				if(m_schedUcCyclesDone - (m_mmBpSinceUcCycles[i] - 1)
					< policy.hostTransmitBackpressureReleaseUcCycles)
				{
					pos = target;
					MD_TRANSPORT_RECORD(++m_transportScorecard.mmBackpressureParkDecisions[i];);
				}
			}
		}
		// Block link: a producer that waits for the mixer's block toggle learns nothing by running ahead of the
		// mixer, every poll of the pin would have to catch the mixer up. It follows the mixer instead: parked
		// while it is level with it, and run no further than the mixer when it is behind.
		double producerLimit = -1.0;
		if(m_blockLink.active && m_blockLink.producerWaiting && m_schedDspOriginLatched[0] && m_schedDspOriginLatched[1])
		{
			if(dsp2Pos >= dsp1Pos)
				dsp2Pos = target;
			else
				producerLimit = dsp1Pos;
		}
		double minPos = ucPos; int who = 0;			// 0 = UC, 1 = DSP1(mixer), 2 = DSP2(producer)
		if(dsp1Pos < minPos) { minPos = dsp1Pos; who = 1; }
		if(dsp2Pos < minPos) { minPos = dsp2Pos; who = 2; }

		if(minPos >= target)
			return false;							// everything has reached the shared clock

		const double subTarget = (who == 2 && producerLimit >= 0.0)
			? std::min({minPos + quantumFrames, target, producerLimit})
			: std::min(minPos + quantumFrames, target);

		if(who == 0)
		{
#if MD_TRANSPORT_DIAGNOSTICS
			auto& score = m_transportScorecard.backgroundUc;
			++score.calls;
			const auto diagnosticStart = m_schedUcCyclesDone;
			const auto diagnosticTarget = static_cast<uint64_t>(
				std::ceil(subTarget * ucPerFrame));
			const auto diagnosticRequested = diagnosticTarget > diagnosticStart
				? diagnosticTarget - diagnosticStart : 0;
			score.requestedCycles += diagnosticRequested;
			score.maximumRequestedCycles = std::max(
				score.maximumRequestedCycles, diagnosticRequested);
#endif
			// Advance the UC toward subTarget; each processUC() runs one m_uc.exec() (and its HI08
			// callbacks, which catch the target DSP up inline). Guaranteed at least one step; clamped.
			const uint64_t clampStop = m_schedUcCyclesDone + clampCycles;

			uint32_t probeCount = 0;
			m_ucQuietSteps = 0;
			// First host cycle at which this slice's loop test fails; an instruction run stops there as well.
			uint64_t runStop = clampStop;
			if(m_ucRun)
			{
				const auto inSlice = [&](const uint64_t _cycle)
				{
					return static_cast<double>(_cycle) / ucPerFrame < subTarget;
				};
				uint64_t stop = static_cast<uint64_t>(std::ceil(std::max(subTarget, 0.0) * ucPerFrame));
				while(stop > m_schedUcCyclesDone && !inSlice(stop - 1))
					--stop;
				while(inSlice(stop))
					++stop;
				runStop = std::min(stop, clampStop);
			}
			do
			{
			processUC();
			const auto serviceHostCommandWait = [&]
			{
				if(!m_hostCommandWaitHint)
					return;
				const uint32_t waitDsp = m_hostCommandWaitHint - 1u;
				m_hostCommandWaitHint = 0;
				if(m_hostCommandWaitSkip)
					skipHostCommandWait(waitDsp, subTarget, clampStop);
			};
			serviceHostCommandWait();
			bool ranInstructions = false;
			if(m_ucRun && m_ucQuietSteps)
			{
				ranInstructions = runUC(runStop);
				serviceHostCommandWait();
			}
			// Probe periodically within the existing UC slice. A
			// pending host word/wake, restore or MIDI transfer disables skipping.
			// The Monomachine path skips its ColdFire idle loop (BRA.B -2) in
			// chunks. The Machinedrum idles the same way, but its unconditional
			// per-step host pump must not be skipped while a DSP holds an
			// unpumped transmit word: delaying that word would delay the
			// HREQ->IRQ4 edge the idle firmware may be waiting for. With both
			// transmit registers empty the pump is a no-op (no UC reads happen
			// mid-skip, so the latched queue state cannot be observed), and the
			// skip stays transparent.
			const bool dspTxClear = !m_dspMixer.hdi08().hasTX()
				&& !m_dspProducer.hdi08().hasTX();
			if((((probeCount++ & 15u) == 0) || ranInstructions) && (isMonomachine() || dspTxClear)
				&& m_schedUcCyclesDone < clampStop
					&& !m_pendingFlashRestoreActive.load(std::memory_order_acquire)
					&& !m_schedulerHostPumpDirty.load(std::memory_order_acquire)
					&& !m_dspMixer.hasDeferredHostRx() && !m_dspProducer.hasDeferredHostRx()
					&& !m_midiSysexTransfer.ownsMidiWire() && m_midiInByteCursor == 0)
				{
					const double remaining = (subTarget
						- static_cast<double>(m_schedUcCyclesDone) / ucPerFrame) * ucPerFrame;
					if(remaining >= 16.0)
					{
						auto maxCycles = static_cast<uint32_t>(std::min<double>(
							remaining, static_cast<double>(clampStop - m_schedUcCyclesDone)));
						if(!m_scheduledMidi.empty())
						{
							const auto deadline = m_scheduledMidi.front().cycle;
							maxCycles = deadline <= m_schedUcCyclesDone ? 0
								: static_cast<uint32_t>(std::min<uint64_t>(maxCycles,
									deadline - m_schedUcCyclesDone));
						}
						const auto limit = m_uc.idleSelfBranchInstructions(maxCycles);
						uint32_t instructions = 0;
						// Keep external input polling at each omitted instruction
						// boundary; a producer still wakes the ordinary path.
						// Nothing on this thread changes these sources while instructions are
						// omitted, so the poll only catches a racing producer. Poll once per
						// stride instead of once per two-cycle instruction.
						constexpr uint32_t pollStride = 64;
						while(instructions < limit)
						{
							if(m_panelIn.hasPending() || !m_midiIn.empty()
								|| m_realtimeMidiIn.size() != 0
								|| m_midiSysexTransfer.ownsMidiWire())
								break;
							instructions = std::min(limit, instructions + pollStride);
						}
						if(instructions)
						{
							MD_TRANSPORT_RECORD(m_transportScorecard.idleSelfBranchInstructions
								+= instructions;);
							const auto cycles = instructions * 2;
							// Preserve the host clock seen by the final SIM update.
							m_schedUcCyclesDone += cycles - 2;
							m_uc.advanceIdleSelfBranch(instructions);
							m_schedUcCyclesDone += 2;
						}
					}
				}
			}
			while(static_cast<double>(m_schedUcCyclesDone) / ucPerFrame < subTarget
				&& m_schedUcCyclesDone < clampStop);
#if MD_TRANSPORT_DIAGNOSTICS
			const auto diagnosticExecuted = m_schedUcCyclesDone - diagnosticStart;
			score.executedCycles += diagnosticExecuted;
			score.maximumExecutedCycles = std::max(
				score.maximumExecutedCycles, diagnosticExecuted);
			if(static_cast<double>(m_schedUcCyclesDone) / ucPerFrame >= subTarget)
				++score.reachedTarget;
			else if(m_schedUcCyclesDone >= clampStop)
				++score.hitClamp;
			else
				++score.unexpectedShort;
#endif
		}
		else
		{
			auto& d = (who == 1) ? m_dspMixer : m_dspProducer;
			const uint32_t idx = who - 1;
			const uint64_t startCyc  = d.dsp().getCycles();
			uint64_t targetCyc = m_schedDspOriginCycles[idx]
				+ static_cast<uint64_t>((subTarget - m_schedDspOriginFrame[idx]) * static_cast<double>(g_dsp1CyclesPerEsaiFrame));
			if(targetCyc <= startCyc)
				targetCyc = startCyc + 1;			// guarantee >=1 step of progress (float rounding)
			uint64_t stopCyc = std::min(targetCyc, startCyc + clampCycles);
			/*	Monomachine block link: a DSP that has a host command to take runs its handler as a long interrupt,
				and the handler of the peek command waits in there for the ColdFire's next word. The ColdFire does
				not run while this slice does, so the DSP would wait for the rest of the slice, and its peripherals
				do not run inside a long interrupt: every codec word of that time comes late, by up to 1.3 frames.
				On the serial path the DSPs mostly advance in the short runs that the link's words cause; without
				them a slice is a whole quantum, and late codec words were more than twice as frequent. A slice
				that has a command to serve is kept to one link slot, which hands the ColdFire its turn.
			*/
			if(m_mmBlockLink.active && d.hdi08().hostCommandBusy())
				stopCyc = std::min(stopCyc, startCyc + MmBlockLink::SlotCycles);
#if MD_TRANSPORT_DIAGNOSTICS
			auto& score = m_transportScorecard.backgroundDsp[idx];
			++score.calls;
			const auto diagnosticRequested = targetCyc - startCyc;
			score.requestedCycles += diagnosticRequested;
			score.maximumRequestedCycles = std::max(
				score.maximumRequestedCycles, diagnosticRequested);
#endif
			if(m_schedBoundedJit)
				d.dsp().execUntilCycles(stopCyc);
			else
			{
				d.dsp().exec();
				while(d.dsp().getCycles() < stopCyc)
					d.dsp().exec();
			}
#if MD_TRANSPORT_DIAGNOSTICS
			const auto diagnosticExecuted = d.dsp().getCycles() - startCyc;
			score.executedCycles += diagnosticExecuted;
			score.maximumExecutedCycles = std::max(
				score.maximumExecutedCycles, diagnosticExecuted);
			if(d.dsp().getCycles() >= targetCyc)
				++score.reachedTarget;
			else if(stopCyc < targetCyc && d.dsp().getCycles() >= stopCyc)
				++score.hitClamp;
			else
				++score.unexpectedShort;
#endif
			if(who == 1)
				schedDrainCodecOutput();			// keep the mixer ESSI1 output ring shallow
		}



		return true;
	}

	bool Hardware::runUC(const uint64_t _sliceStop)
	{
		// processUC does four things around every ColdFire instruction: it polls the external sources (panel,
		// MIDI, SysEx transfer, project restore, scheduled MIDI), pumps the DSP host ports, steps the SIM
		// (timers, panel UART) and hands SIM interrupts to the CPU. A run is a stretch of instructions for
		// which all four are known to do nothing, so they are left out:
		//  - the caller only starts a run right after a full pass found the external sources idle (the same
		//    test that opens the quiet lane), and a scheduled MIDI event bounds the run;
		//  - the host pump has nothing to do while its wake flag is clear and no staged DSP word comes due;
		//    only a host port access can set the flag, and such an access ends the run;
		//  - the SIM is stepped once for the whole run. That is the same as stepping it per instruction as
		//    long as no timer or UART event falls inside, so the instruction that reaches the next event is
		//    the last one of the run. An instruction that touches anything but plain RAM first pays the
		//    cycles owed (so a register read sees the SIM at its own time) and is the last one too.
		// An instruction starts under exactly the conditions under which the per-instruction loop would have
		// started it, so the slice ends on the same instruction.
		// When a run ended only because its last instruction left plain RAM, the host pump is given its turn
		// as the quiet lane gives it, and the next run starts at once.
		uint64_t instructions = 0;
		uint64_t runs = 0;
		for(;;)
		{
			if(m_schedulerHostPumpDirty.load(std::memory_order_acquire)
				|| m_uc.getSim().needsInterruptCheck() || m_hostCommandWaitHint)
				break;

			// A staged DSP word and a scheduled MIDI event are serviced before the first instruction that
			// starts at or after their cycle.
			uint64_t stop = _sliceStop;
			if(m_dspMixer.hasDeferredHostRx())
				stop = std::min(stop, m_dspMixer.deferredHostRxReadyCycle());
			if(m_dspProducer.hasDeferredHostRx())
				stop = std::min(stop, m_dspProducer.deferredHostRxReadyCycle());
			if(!m_scheduledMidi.empty())
				stop = std::min(stop, m_scheduledMidi.front().cycle);
			if(stop <= m_schedUcCyclesDone)
				break;
			const uint64_t budget = stop - m_schedUcCyclesDone;

			// The next SIM event. Zero: one is latched already and the per-instruction path has to inject it.
			uint64_t event = std::numeric_limits<uint64_t>::max();
			for(const auto deadline : {m_uc.getSim().cyclesUntilNextTimerInterrupt(),
				m_uc.getSim().cyclesUntilNextUartTransmit()})
			{
				if(deadline != Sim::g_noTimerInterruptDeadline)
					event = std::min<uint64_t>(event, deadline);
			}
			if(!event)
				break;

			// The instruction that reaches a SIM event or the end of what may run is the last one, and so is
			// one that left plain RAM, took an interrupt or is the idle loop's self-branch.
			++runs;
			m_uc.beginRun();
			uint64_t elapsed = 0;
			uint64_t count = 0;
			const uint32_t cycles = m_uc.execRun(std::min(event, budget), m_schedUcCyclesDone, elapsed, count);
			instructions += count;
			const bool leftRamOnly = m_uc.runOnlyLeftRam() && elapsed < event && elapsed < budget;
			// As everywhere else, the SIM update of an instruction sees the host clock before it.
			m_uc.endRun(cycles);
			m_schedUcCyclesDone += cycles;
			m_ucLastInstructionCycles = cycles;
			if(!leftRamOnly)
				break;
			// What processUC's quiet lane does before the next instruction.
			if(!isMonomachine()
				|| m_schedulerHostPumpDirty.load(std::memory_order_acquire)
				|| m_dspMixer.hasDeferredHostRx() || m_dspProducer.hasDeferredHostRx())
				pumpDsp2HostRequest();
		}
		if(!runs)
			return false;
		m_ucInstructionCount += instructions;
		// The next processUC is a full pass again.
		m_ucQuietSteps = 0;
		m_ucRuns += runs;
		m_ucRunInstructions += instructions;
		return true;
	}

	void Hardware::skipHostCommandWait(const uint32_t _dspIndex, const double _subTarget, const uint64_t _clampStop)
	{
		// The instruction that has just run read DSP _dspIndex's command vector register and found the host
		// command outstanding. Two such reads at the same place exactly two instructions apart are one
		// iteration of the firmware's wait loop (the read and the branch back to it); the cycles between them
		// are the loop's period, taken from what was executed and not from a timing table.
		const uint32_t i = _dspIndex & 1;
		const uint32_t pc = m_uc.getPC();
		const bool repeat = m_hostCommandWait.pc == pc && m_hostCommandWait.dsp == i
			&& m_hostCommandWait.instruction + 2 == m_ucInstructionCount;
		const uint64_t period = m_schedUcCyclesDone - m_hostCommandWait.cycle;
		m_hostCommandWait = {pc, i, m_ucInstructionCount, m_schedUcCyclesDone};
		const uint32_t readCycles = m_ucLastInstructionCycles;
		if(!repeat || period <= readCycles || period > 64)
			return;

		// Nothing outside the loop may want service: the same conditions as the idle skip in schedStep.
		if(m_schedUcCyclesDone >= _clampStop
			|| m_pendingFlashRestoreActive.load(std::memory_order_acquire)
			|| m_schedulerHostPumpDirty.load(std::memory_order_acquire)
			|| m_midiSysexTransfer.ownsMidiWire() || m_midiInByteCursor != 0
			|| m_panelIn.hasPending() || !m_midiIn.empty() || m_realtimeMidiIn.size() != 0)
			return;

		auto& d = (i == 0) ? m_dspMixer : m_dspProducer;
		if(!m_schedDspOriginLatched[i] || !d.booted()
			|| m_schedUcCyclesDone <= m_schedDspOriginUcCycles[i])
			return;
		const auto& window = (i == 0) ? memorymap::g_dsp1Hdi08 : memorymap::g_dsp2Hdi08;
		if(!m_uc.atByteReadWaitLoop(window.begin + static_cast<uint32_t>(mc68k::PeriphAddress::HdiCVR)))
			return;

		// A poll at host cycle c first catches the DSP up to c (schedCatchUpDsp). That runs nothing while the
		// catch-up target does not exceed the DSP's position, and then the poll's answer cannot change either:
		// a pending command stays pending, and an accepted one stays hidden until the host reaches the cycle
		// of its acceptance. lastQuietPoll is the last host cycle for which both hold.
		constexpr uint64_t dspHz = g_dsp1CyclesPerEsaiFrame * g_samplerate;
		const uint64_t dspNow = d.dsp().getCycles();
		const auto catchUpTarget = [&](const uint64_t _hostCycle)
		{
			return dspCatchupDeadline<g_ucClockHz, dspHz>(m_schedDspOriginCycles[i],
				_hostCycle - m_schedDspOriginUcCycles[i]);
		};
		uint64_t lastQuietPoll = hostRxReadyCycle(i, dspNow);
		while(catchUpTarget(lastQuietPoll + 1) <= dspNow)
			++lastQuietPoll;
		while(lastQuietPoll > m_schedUcCyclesDone && catchUpTarget(lastQuietPoll) > dspNow)
			--lastQuietPoll;
		if(!d.hdi08().hostCommandPending())
		{
			const uint64_t visible = hostRxReadyCycle(i, d.hdi08().hostCommandAcceptedCycle());
			if(visible <= m_schedUcCyclesDone)
				return;
			lastQuietPoll = std::min(lastQuietPoll, visible - 1);
		}

		// After the read that has just run the loop continues: branch, read, branch, read, ... The k-th
		// skipped read starts at now + k * period - readCycles.
		const uint64_t firstRead = m_schedUcCyclesDone + period - readCycles;
		if(lastQuietPoll < firstRead)
			return;
		uint64_t iterations = (lastQuietPoll - firstRead) / period + 1;

		// Stay inside this UC slice and stop before anything that the per-instruction path would service:
		// a staged DSP word becoming readable, a scheduled MIDI event, a timer interrupt, a panel UART
		// character. The ordinary path then runs the instruction that reaches it.
		const double ucPerFrame = schedUcCyclesPerFrame();
		const double remaining = (_subTarget - static_cast<double>(m_schedUcCyclesDone) / ucPerFrame) * ucPerFrame;
		if(remaining < static_cast<double>(period))
			return;
		uint64_t maxCycles = static_cast<uint64_t>(std::min<double>(remaining,
			static_cast<double>(_clampStop - m_schedUcCyclesDone)));
		const auto before = [&](const uint64_t _hostCycle)
		{
			maxCycles = _hostCycle <= m_schedUcCyclesDone ? 0
				: std::min(maxCycles, _hostCycle - m_schedUcCyclesDone);
		};
		if(m_dspMixer.hasDeferredHostRx())
			before(m_dspMixer.deferredHostRxReadyCycle());
		if(m_dspProducer.hasDeferredHostRx())
			before(m_dspProducer.deferredHostRxReadyCycle());
		if(!m_scheduledMidi.empty())
			before(m_scheduledMidi.front().cycle);
		for(const auto deadline : {m_uc.getSim().cyclesUntilNextTimerInterrupt(),
			m_uc.getSim().cyclesUntilNextUartTransmit()})
		{
			if(deadline == Sim::g_noTimerInterruptDeadline)
				continue;
			maxCycles = deadline ? std::min<uint64_t>(maxCycles, deadline - 1) : 0;
		}
		iterations = std::min(iterations, maxCycles / period);
		if(!iterations)
			return;

		const uint64_t cycles = iterations * period;
		// Preserve the host clock seen by the final SIM update, as the idle skip does.
		m_schedUcCyclesDone += cycles - readCycles;
		m_uc.advanceWaitLoop(static_cast<uint32_t>(cycles));
		m_schedUcCyclesDone += readCycles;
		m_ucInstructionCount += iterations * 2;
		m_hostCommandWait.instruction = m_ucInstructionCount;
		m_hostCommandWait.cycle = m_schedUcCyclesDone;
		++m_hostCommandWaitSkips;
		m_hostCommandWaitSkippedIterations += iterations;
	}

	uint64_t Hardware::hostRxReadyCycle(const uint32_t _dspIndex,
		const uint64_t _dspCycle) const
	{
		// Use integer boot coordinates so even a long-running machine retains
		// the fractional remainder that determines the first safe host cycle.
		const auto index = _dspIndex & 1;
		if(!m_schedDspOriginLatched[index]
			|| _dspCycle < m_schedDspOriginCycles[index])
			return m_schedUcCyclesDone;
		return hostReceiveDeadline<g_ucClockHz, g_dsp1CyclesPerEsaiFrame * g_samplerate>(
			m_schedDspOriginUcCycles[index], _dspCycle - m_schedDspOriginCycles[index]);
	}

	void Hardware::schedCatchUpDsp(const uint32_t _dspIndex)
	{
		// Run the target DSP inline up to the UC's current machine time
		// (the caller's point in the boot handshake) before a host access. This is what advances the
		// DSP in fine lockstep with the UC's poll loops, so the UC's ISR/reply polls converge instead
		// of spinning while the DSP is frozen for the UC's whole background quantum. Bounded by the
		// catch-up clamp; monotone (never runs the DSP backwards or past the UC).
		const uint32_t i = _dspIndex & 1;
#if MD_TRANSPORT_DIAGNOSTICS
		auto& score = m_transportScorecard.coldFireToDsp[i];
		++score.calls;
#endif
		if(!m_schedDspOriginLatched[i])
		{
			MD_TRANSPORT_RECORD(++score.originUnavailable;);
			return;									// not yet rate-locked (still booting) - nothing to catch up
		}
		auto& d = (i == 0) ? m_dspMixer : m_dspProducer;

		if(m_schedUcCyclesDone <= m_schedDspOriginUcCycles[i])
		{
			MD_TRANSPORT_RECORD(++score.timeUnavailable;);
			return;
		}
		const uint64_t targetCyc = dspCatchupDeadline<g_ucClockHz,
			g_dsp1CyclesPerEsaiFrame * g_samplerate>(m_schedDspOriginCycles[i],
				m_schedUcCyclesDone - m_schedDspOriginUcCycles[i]);
		const uint64_t startCyc = d.dsp().getCycles();
		if(startCyc >= targetCyc)
		{
			MD_TRANSPORT_RECORD(++score.alreadyAtTarget;);
			return;
		}
		const auto policy = transportPolicy(m_model);
		const uint64_t clampStop = startCyc + policy.catchUpMaxDspCycles;
		MD_TRANSPORT_RECORD(const auto requested = targetCyc - startCyc;
			score.requestedCycles += requested;
			score.maximumRequestedCycles = std::max(score.maximumRequestedCycles, requested););
		// MM flow control: a host-TX-backlogged DSP does not advance in catch-up either - the
		// catch-up loops are how a DSP outruns the UC by thousands of words in the first place
		// (see the schedStep backpressure comment). MD path untouched.
		const bool s_mmBp = isMonomachine();
		// Without the backpressure gate the loop below is "run blocks until the first one reaches
		// the stop cycle", which is what the bounded trampoline does under a single entry.
		if(!s_mmBp && m_schedBoundedJit)
			d.dsp().execUntilCycles(std::min(targetCyc, clampStop));
		else
			while(d.dsp().getCycles() < targetCyc && d.dsp().getCycles() < clampStop
				&& (!s_mmBp
					|| d.hostTxBacklog() <= policy.hostTransmitBackpressureThresholdWords))
				d.dsp().execInlinePeripheralCheck();
		MD_TRANSPORT_RECORD(const auto executed = d.dsp().getCycles() - startCyc;
			score.executedCycles += executed;
			score.maximumExecutedCycles = std::max(score.maximumExecutedCycles, executed);
			if(d.dsp().getCycles() >= targetCyc)
				++score.reachedTarget;
			else if(d.dsp().getCycles() >= clampStop)
				++score.hitClamp;
			else if(s_mmBp && d.hostTxBacklog()
				> policy.hostTransmitBackpressureThresholdWords)
				++score.stoppedByBackpressure;
			else
				++score.unexpectedShort;);
	}

	void Hardware::schedCatchUpDspToDsp(const uint32_t _consumer, const uint32_t _producer)
	{
		// Before a producer DSP enqueues a link frame into the ESSI route,
		// consumer DSP's input ring, advance the CONSUMER to the producer's current machine time - so a
		// frame is never consumed "before" (in DSP-time) it was produced, nor an arbitrary quantum
		// late. The reentrancy guard stops the consumer's own back-channel pushes from recursing into a
		// second catch-up (they just enqueue non-blocking; that DSP is caught up at its next link frame
		// or by the scheduler). Bounded by the catch-up clamp; only ever runs a DSP forward.
		const uint32_t c = _consumer & 1;
		const uint32_t p = _producer & 1;
#if MD_TRANSPORT_DIAGNOSTICS
		auto& score = m_transportScorecard.dspToDsp[c];
		++score.calls;
#endif
		if(m_schedInLinkDelivery)
		{
			MD_TRANSPORT_RECORD(++score.reentrant;);
			return;
		}

		if(!m_schedDspOriginLatched[c] || !m_schedDspOriginLatched[p])
		{
			MD_TRANSPORT_RECORD(++score.originUnavailable;);
			return;
		}
		auto& d = (c == 0) ? m_dspMixer : m_dspProducer;
		const double producerPos = schedDspFramePos(p);
		const double deltaFrames = producerPos - m_schedDspOriginFrame[c];
		if(deltaFrames <= 0.0)
		{
			MD_TRANSPORT_RECORD(++score.timeUnavailable;);
			return;
		}
		const uint64_t targetCyc = m_schedDspOriginCycles[c]
			+ static_cast<uint64_t>(deltaFrames * static_cast<double>(g_dsp1CyclesPerEsaiFrame));
		if(d.dsp().getCycles() >= targetCyc)
		{
			MD_TRANSPORT_RECORD(++score.alreadyAtTarget;);
			// Most link writes arrive after the consumer's ordinary scheduler slice already
			// reached this producer timestamp. The old zero-iteration path merely entered and
			// left the reentrancy guard; returning here is equivalent and avoids that hot cost.
			return;
		}
		const auto policy = transportPolicy(m_model);
		const uint64_t startCyc = d.dsp().getCycles();
		const uint64_t clampStop = startCyc + policy.catchUpMaxDspCycles;
		MD_TRANSPORT_RECORD(const auto requested = targetCyc - startCyc;
			score.requestedCycles += requested;
			score.maximumRequestedCycles = std::max(score.maximumRequestedCycles, requested););
		m_schedInLinkDelivery = true;
		const bool bpGate = isMonomachine();
		if(!bpGate && m_schedBoundedJit)
			d.dsp().execUntilCycles(std::min(targetCyc, clampStop));
		else
			while(d.dsp().getCycles() < targetCyc && d.dsp().getCycles() < clampStop
				&& (!bpGate
					|| d.hostTxBacklog() <= policy.hostTransmitBackpressureThresholdWords))
				d.dsp().execInlinePeripheralCheck();
		m_schedInLinkDelivery = false;
		MD_TRANSPORT_RECORD(const auto executed = d.dsp().getCycles() - startCyc;
			score.executedCycles += executed;
			score.maximumExecutedCycles = std::max(score.maximumExecutedCycles, executed);
			if(d.dsp().getCycles() >= targetCyc)
				++score.reachedTarget;
			else if(d.dsp().getCycles() >= clampStop)
				++score.hitClamp;
			else if(bpGate && d.hostTxBacklog()
				> policy.hostTransmitBackpressureThresholdWords)
				++score.stoppedByBackpressure;
			else
				++score.unexpectedShort;);
	}

	void Hardware::advancePlusDriveFormatWatch()
	{
		const auto& drive = m_uc.getSim().getPlusDrive();
		if(!m_plusDriveFormatWatchDecided)
		{
			// Decided once, on the first scheduled interval: only a boot that
			// probes a blank drive runs the format that ends at PLEASE REBOOT.
			m_plusDriveFormatWatchDecided = true;
			m_plusDriveFormatWatchArmed = isPlusDriveConnected()
				&& drive.storedSectorCount() == 0;
			m_plusDriveFormatWatchCommands = drive.commandCount();
			m_plusDriveFormatWatchCycle = 0;
			return;
		}
		const auto commands = drive.commandCount();
		const auto now = m_uc.getCycles();
		if(commands != m_plusDriveFormatWatchCommands)
		{
			m_plusDriveFormatWatchCommands = commands;
			m_plusDriveFormatWatchCycle = now;
			return;
		}
		// The OS 1.63 format writes for about 6 s with gaps under 250 ms, then stops.
		constexpr uint64_t quietPeriod = g_ucClockHz * 3;
		if(drive.storedSectorCount() == 0 || now - m_plusDriveFormatWatchCycle < quietPeriod)
			return;
		m_plusDriveFormatWatchArmed = false;
		m_plusDriveFormatRebootPending.store(true, std::memory_order_release);
	}

	void Hardware::advance(const uint32_t _machineFrames)
	{
		if(!m_plusDriveFormatWatchDecided)
			advancePlusDriveFormatWatch();
		serviceRamRecordingMode();
		m_schedFramesTotal += static_cast<double>(_machineFrames);

		while(schedStep())
		{
		}

		schedDrainCodecOutput();					// final drain (also covers a UC-only advance window)
		advanceFactoryFlashCapture();
		if(m_plusDriveFormatWatchArmed)
			advancePlusDriveFormatWatch();
		// Never make the emulation/audio thread wait for a UI snapshot read. If the
		// reader owns the short copy lock, the next machine interval republishes.
		m_frontPanelPublisher->tryPublish(m_frontPanel);
	}

	void Hardware::requestRamRecordingMode(const RamRecordingMode _mode)
	{
		m_ramRecordingMode = _mode;
		m_ramRecordingModePending = supportsRamRecordingMode();
	}

	void Hardware::serviceRamRecordingMode()
	{
		if(!m_ramRecordingModePending || !isFirmwareMidiReady())
			return;
		switch(setRamPackingMode(m_dspProducer.dsp(), m_ramRecordingMode))
		{
		case RamPackingUpdate::Busy:
			return;
		case RamPackingUpdate::Applied:
		case RamPackingUpdate::AlreadyApplied:
			m_ramRecordingModePending = false;
			return;
		case RamPackingUpdate::UnexpectedCode:
			m_ramRecordingModePending = false;
			std::fprintf(stderr,
				"[MD] RAM recording compatibility mode unavailable: unexpected loaded program\n");
			return;
		}
	}

	namespace
	{
		uint64_t delayedMidiDeadline(const uint64_t _sample, const uint32_t _latency)
		{
			constexpr auto maximum = std::numeric_limits<uint64_t>::max();
			return midiReceiveDeadline<g_ucClockHz, g_samplerate>(
				_latency > maximum - _sample ? maximum : _sample + _latency);
		}
	}

	void Hardware::retimeMidi(const uint32_t _extraLatency)
	{
		// Plugin serializes this control operation with rendering. Recompute all
		// pending deadlines from their undelayed positions so a reduction cannot
		// let a new Note Off/Stop overtake an older Note On/Start. Past deadlines
		// stay ordered and drain at the next instruction boundary.
		m_scheduledMidi.retime([&](uint64_t sample) {
			return delayedMidiDeadline(sample, _extraLatency);
		});
	}

	bool Hardware::scheduleMidi(const synthLib::SMidiEvent& _ev, const uint32_t _extraLatency)
	{
		constexpr auto maximum = std::numeric_limits<uint64_t>::max();
		const auto frame = static_cast<uint64_t>(m_schedFramesTotal);
		const auto offset = static_cast<uint64_t>(_ev.offset);
		const auto sample = offset > maximum - frame ? maximum : frame + offset;
		if(!m_scheduledMidi.push(_ev, delayedMidiDeadline(sample, _extraLatency), sample))
		{
			++m_scheduledMidiOverflow;
			return false;
		}
		if(_ev.source != synthLib::MidiEventSource::Internal
			&& (_ev.sysex.empty() || !automation::sysex::isReadOnlyRequest(m_model, _ev.sysex)))
			registerExternalInteraction();
		return true;
	}

	void Hardware::pumpScheduledMidi()
	{
		while(m_scheduledMidi.ready(m_schedUcCyclesDone))
		{
			const auto& event = m_scheduledMidi.front().event;
			const auto type = static_cast<uint8_t>(event.a & 0xf0);
			const bool pad = !isMonomachine() && event.sysex.empty()
				&& (type == synthLib::M_NOTEON || type == synthLib::M_NOTEOFF)
				&& event.b >= 36 && event.b <= 51;
			if(pad)
			{
				if(type == synthLib::M_NOTEON && event.c != 0)
				{
					// Admit a complete press/release pulse, retaining it if UART2 is
					// full. Host notes must not be coalesced into a UI row snapshot.
					if(m_uc.availablePanelRxBytes() < 4)
						return;
					const auto padIndex = static_cast<uint8_t>(event.b - 36);
					const auto row = static_cast<uint8_t>(0x20 + (padIndex >> 3));
					const auto mask = static_cast<uint8_t>(1u << (padIndex & 7));
					m_uc.queuePanelRx(row);
					m_uc.queuePanelRx(mask);
					m_uc.queuePanelRx(row);
					m_uc.queuePanelRx(0);
					synthLib::RealtimeInstrumentation::recordCurrentPanelDelivery(
						static_cast<uint32_t>(m_model), row, mask);
					synthLib::RealtimeInstrumentation::recordCurrentPanelDelivery(
						static_cast<uint32_t>(m_model), row, 0);
				}
			}
			else
			{
				// Both this producer and Device/control callers hold the owning
				// Plugin lock. Do not enter the blocking ring operation when full.
				if(m_midiIn.full())
					return;
				m_midiIn.push_back(event);
			}
			m_scheduledMidi.pop();
		}
	}

	bool Hardware::sendMidi(const synthLib::SMidiEvent& _ev)
	{
		// Internal clock traffic and the controller's exact read-only state queries
		// do not affect the factory baseline. All other routable traffic does.
		if(_ev.source != synthLib::MidiEventSource::Internal
			&& (_ev.sysex.empty() || !automation::sysex::isReadOnlyRequest(
				m_model, _ev.sysex)))
			registerExternalInteraction();
		m_midiIn.push_back(_ev);
		return true;
	}

	void Hardware::pumpMidiIngress()
	{
		const auto pumpRealtime = [this](const bool _hasBoundary,
			const size_t _writeBoundary)
		{
			uint8_t byte = 0;
			while(m_realtimeMidiIn.tryPeek(byte))
			{
				if(_hasBoundary
					&& m_realtimeMidiIn.sizeBefore(_writeBoundary) == 0)
					return true;
				if(!m_uc.tryQueueMidiRx(byte))
					return false;
				uint8_t committed = 0;
				if(!m_realtimeMidiIn.tryPop(committed))
					return false;
			}
			return true;
		};

		const auto pumpGeneralFront = [this]()
		{
			if(m_midiIn.empty())
				return false;
			if(m_midiInByteCursor == 0 && m_midiSysexTransfer.ownsMidiWire())
				return false;
			const auto& event = m_midiIn.front();
			const auto type = static_cast<uint8_t>(event.a & 0xf0);
			const size_t byteCount = !event.sysex.empty() ? event.sysex.size()
				: event.a == synthLib::M_SONGPOSITION ? 3u
				: (type == synthLib::M_PROGRAMCHANGE || type == synthLib::M_AFTERTOUCH
					|| event.a == synthLib::M_QUARTERFRAME || event.a == synthLib::M_SONGSELECT)
					? 2u : type < 0xf0 ? 3u : 1u;
			while(m_midiInByteCursor < byteCount)
			{
				const auto cursor = m_midiInByteCursor;
				const uint8_t byte = !event.sysex.empty() ? event.sysex[cursor]
					: cursor == 0 ? event.a : cursor == 1 ? event.b : event.c;
				if(!m_uc.tryQueueMidiRx(byte))
					return false;
				++m_midiInByteCursor;
			}
			(void)m_midiIn.pop_front();
			m_midiInByteCursor = 0;
			return true;
		};

		// A file transfer owns the wire, but never splits an event already admitted.
		// Realtime bytes queued before start also cross before its payload.
		if(m_midiSysexTransfer.ownsMidiWire())
		{
			if(m_midiInByteCursor != 0 && !pumpGeneralFront())
				return;
			(void)pumpRealtime(true,
				m_midiSysexTransfer.realtimeWriteBoundary());
			return;
		}

		// Once a normal MIDI event has begun, finish it before switching back to the
		// semantic byte queue. At event boundaries semantic commands retain their old
		// priority over general host input.
		if(m_midiInByteCursor == 0 && !pumpRealtime(false, 0))
			return;
		while(!m_midiIn.empty())
		{
			if(!pumpGeneralFront())
				return;
			if(!pumpRealtime(false, 0))
				return;
		}
	}

	bool Hardware::startMidiSysexTransfer(PreparedMidiSysexTransfer& _transfer)
	{
		if(isProjectStateRestorePending() || _transfer.model() != m_model)
			return false;
		if(!m_midiSysexTransfer.start(
			_transfer, m_realtimeMidiIn.writePosition()))
			return false;
		registerExternalInteraction();
		return true;
	}

}
