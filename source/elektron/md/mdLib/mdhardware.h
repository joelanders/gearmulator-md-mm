#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "mdblocklink.h"
#include "mmblocklink.h"
#include "mddsp.h"
#include "mdfrontpanel.h"
#include "mdhostaudioqueue.h"
#include "mdmc.h"
#include "mdpanel.h"
#include "mdrealtimemidiqueue.h"
#include "mdrom.h"
#include "mdscheduledmidi.h"
#include "mdstate.h"
#include "mdsysextransfer.h"
#include "mdturbomidi.h"
#include "mdtransportdiagnostics.h"
#include "mdtypes.h"

#include "synthLib/audioTypes.h"
#include "synthLib/midiTypes.h"

namespace md
{
	// One scheduler slice can finish its current JIT block after crossing a cycle
	// target. Keep a small, reported input look-ahead so those codec reads never
	// need samples from a future host callback.
	inline constexpr uint32_t g_hostAudioInputSafetyFrames = 64;

	class Device;

	struct FactoryFlashSnapshot
	{
		std::vector<uint8_t> cache;
		std::vector<uint8_t> baseline;
	};

	// md::Hardware models the Elektron ColdFire MCU and two DSP56303s. A single
	// deterministic interleave scheduler advances all three processors against a
	// shared machine clock on the calling thread.
	//
	// Topology: DSP2 (voice PRODUCER, 0x600000) -> DSP1 (MIXER/codec, 0x500000) -> DAC.
	// The mixer is the "main" DSP: it drives the audio output and its ESSI frame
	// counter is the master clock the MCU is paced against.
	// -------------------------------------------------------------------------
	class Hardware
	{
	public:
		using AudioOutputs = std::array<std::vector<dsp56k::TWord>, 6>;
		Hardware(const std::vector<uint8_t>& _romData = {}, const std::string& _romName = {},
			MachineModel _model = MachineModel::Machinedrum,
			const std::vector<uint8_t>& _initialPatchRam = {},
			std::shared_ptr<FrontPanelPublisher> _frontPanelPublisher = {},
			const std::vector<uint8_t>& _initialFlash = {},
			const std::vector<uint8_t>& _factoryFlashCache = {},
			const FlashSectorOverlay& _pendingFlashOverlay = {});
		Hardware(const std::vector<uint8_t>& _romData, const std::string& _romName,
			MachineModel _model, const std::vector<uint8_t>& _initialPatchRam,
			std::shared_ptr<FrontPanelPublisher> _frontPanelPublisher,
			const std::vector<uint8_t>& _initialFlash,
			const std::vector<uint8_t>& _factoryFlashCache,
			const FlashSectorOverlay& _pendingFlashOverlay,
			const std::vector<uint8_t>& _initialUserFlash);
		~Hardware();

		bool isValid() const;
		MachineModel getModel() const { return m_model; }
		bool isMonomachine() const { return m_model == MachineModel::Monomachine; }
		bool isAudioReady() const
		{
			return m_dspMixer.booted() && m_dspProducer.booted();
		}
		// Explicit firmware boundary for host MIDI commands. DSP boot alone is too
		// early, while rendered LCD pixels are presentation data and vary by ROM.
		bool isFirmwareMidiReady() const
		{
			return isAudioReady() && m_uc.isPanelHandshakeComplete()
				&& m_uc.isMidiReceiveReady();
		}
		uint64_t firmwareFingerprint() const { return m_firmwareFingerprint; }
		bool supportsRamRecordingMode() const
		{
			return m_model == MachineModel::Machinedrum
				&& m_firmwareFingerprint == g_mdOs163Fingerprint;
		}
		void requestRamRecordingMode(RamRecordingMode _mode);
		RamRecordingMode requestedRamRecordingMode() const { return m_ramRecordingMode; }
		// Codec frames thrown away on their way to the host, and host output frames
		// left silent because the codec delivered theirs too late. Either is a click.
		uint64_t hostAudioOverflowCount() const
		{
			return m_schedHostAudioOverflow.load(std::memory_order_relaxed);
		}
		uint64_t hostAudioUnderflowCount() const
		{
			return m_schedHostAudioUnderflow.load(std::memory_order_relaxed);
		}
		// Codec frames carried over from the last host block. Same thread as processAudio.
		size_t hostAudioQueuedFrames() const { return m_schedHostAudio.size(); }
		uint64_t hostAudioInputUnderflowCount() const
		{
			return hostAudioInputUnderflowCount(0) + hostAudioInputUnderflowCount(1);
		}
		uint64_t hostAudioInputUnderflowCount(const size_t _dspIndex) const
		{
			return m_hostAudioInputUnderflow.at(_dspIndex).load(std::memory_order_relaxed);
		}
		uint64_t hostAudioInputOverflowCount() const
		{
			return hostAudioInputOverflowCount(0) + hostAudioInputOverflowCount(1);
		}
		uint64_t hostAudioInputOverflowCount(const size_t _dspIndex) const
		{
			return m_hostAudioInputOverflow.at(_dspIndex).load(std::memory_order_relaxed);
		}
		void resetHostAudioInputQueueTelemetry()
		{
			for(auto& counter : m_hostAudioInputUnderflow)
				counter.store(0, std::memory_order_relaxed);
			for(auto& counter : m_hostAudioInputOverflow)
				counter.store(0, std::memory_order_relaxed);
		}
		size_t queuedMidiRxBytes() const { return m_uc.queuedMidiRxBytes(); }
		size_t midiRxOverflowCount() const { return m_uc.midiRxOverflowCount(); }
		uint64_t midiTxOverflowCount() const { return m_uc.midiTxOverflowCount(); }
		uint64_t midiRxConsumedCount() const { return m_uc.midiRxConsumedCount(); }

		Microcontroller& getUC() { return m_uc; }
		std::vector<uint8_t> copyPatchRam() const;
		std::vector<uint8_t> copyFlashData() const { return m_uc.copyFlashData(); }
		std::vector<uint8_t> copyUserFlash() const { return m_uc.copyUserFlash(); }
		// Machinedrum +Drive. The sparse MDPD image is project-owned machine data.
		// No drive is connected until a project, the standalone checkpoint, or an
		// explicit user action installs one; an empty copy means "no +Drive".
		// While first-run UW factory initialization is expected the drive stays
		// electrically disconnected: OS 1.63 skips writing the factory sample bank
		// to UW flash when a drive is present, which would change the shared factory
		// cache. It connects on the reboot that follows initialization.
		bool hasPlusDrive() const { return m_plusDrivePresent; }
		// OS 1.63 probes the drive while booting. A drive installed after the
		// firmware started executing needs a cold reboot before it is used.
		bool hasFirmwareStarted() const { return m_uc.getCycles() != 0; }
		bool isPlusDriveConnected() const;
		std::vector<uint8_t> copyPlusDriveData() const;
		// Install (and connect) a validated sparse image. Only valid while the
		// machine is stopped or under the owning Device lock.
		bool installPlusDrive(const std::vector<uint8_t>& _data, bool _dirty = false);
		bool plusDriveDirty() const { return m_plusDrivePresent && m_uc.plusDriveDirty(); }
		// OS 1.63 formats a blank +Drive while booting and then halts at PLEASE REBOOT,
		// waiting for a power cycle. True once this machine booted with a blank drive
		// connected and the drive has been quiet for a while after the format wrote it.
		// The processor answers it with the same in-process reboot the user could request.
		bool isPlusDriveFormatRebootPending() const
		{
			return m_plusDriveFormatRebootPending.load(std::memory_order_acquire);
		}
		uint64_t plusDriveGeneration() const { return m_uc.plusDriveGeneration(); }
		void markPlusDrivePersisted(const uint64_t _generation)
		{
			m_uc.markPlusDrivePersisted(_generation);
		}
		// Exchange +Drive ownership between two stopped machines in O(1).
		void exchangePlusDriveState(Hardware& _other);
		const std::vector<uint8_t>& flashBaseline() const { return m_rom.data(); }
		bool flashDirty() const { return m_uc.flashDirty(); }
		bool factoryFlashCacheReady();
		bool isFactoryFlashCacheReady() const
		{
			return m_factoryFlashReady.load(std::memory_order_acquire);
		}
		bool isFactoryFlashInitializationExpected() const
		{
			return m_factoryFlashInitializationExpected;
		}
		bool isFactoryFlashReadyForReboot() const
		{
			return m_factoryFlashReady.load(std::memory_order_acquire)
				|| (m_externalInteraction.load(std::memory_order_acquire)
					&& m_factoryFlashPreparationReady.load(std::memory_order_acquire));
		}
		bool isFactoryFlashCaptureDisqualified() const
		{
			return m_externalInteraction.load(std::memory_order_acquire)
				&& !m_factoryFlashReady.load(std::memory_order_acquire);
		}
		bool isProjectStateRestorePending() const
		{
			return m_pendingFlashRestoreActive.load(std::memory_order_acquire);
		}
		bool copyFactoryFlashBaseline(std::vector<uint8_t>& _baseline);
		std::vector<uint8_t> copyFactoryFlashCache();
		// Capture immutable source bytes while the machine is pinned. Cache encoding
		// scans the complete flash image and belongs after the outer Device lock is
		// released.
		bool copyFactoryFlashSnapshot(FactoryFlashSnapshot& _snapshot) const;
		bool copyPendingFlashOverlay(FlashSectorOverlay& _overlay) const;
		void disqualifyFactoryFlashCache();
		bool replaceFactoryFlashCache(const std::vector<uint8_t>& _cache);
		bool replaceFlashData(const std::vector<uint8_t>& _data, const bool _dirty)
		{
			if(_dirty)
				registerExternalInteraction();
			return m_uc.replaceFlashData(_data, _dirty);
		}
		// Role accessors used by the HI08 bridge and scheduler.
		Dsp& getDspProducer() { return m_dspProducer; }	// DSP2, index 1
		Dsp& getDspMixer()    { return m_dspMixer; }	// DSP1, index 0 (main/output)

		void processUC();
		void processAudio(uint32_t _frames, uint32_t _latency);
		void processAudio(const synthLib::TAudioOutputs& _outputs, uint32_t _frames, uint32_t _latency);
		void processAudio(const synthLib::TAudioInputs& _inputs,
			const synthLib::TAudioOutputs& _outputs, uint32_t _frames,
			uint32_t _latency);

		// Advance the whole machine by _machineFrames codec frames of shared
		// machine time on the calling thread, with NO background threads. One frame = g_dsp1CyclesPer
		// EsaiFrame (2304) DSP cycles = g_ucClockHz/g_samplerate (about 907.03) UC cycles. UC + both DSPs are
		// stepped event-driven (advance the most-lagging against the shared clock; synchronous HI08
		// catch-up at every host access). Drains the codec output ring so the mixer never blocks.
		// processAudio retains the drained frames; headless callers discard them.
		void advance(uint32_t _machineFrames);

		// Advance DSP _dspIndex to the UC's current machine-time position
		// before a host (HI08) access. Called from the DSP-side HI08
		// bridge so that every ColdFire read/write/CVR sees the target DSP at the same machine time,
		// which is what makes the boot handshake (UC poll <-> DSP reply) converge deterministically.
		void schedCatchUpDsp(uint32_t _dspIndex);
		void notifyHostPumpStateChanged();
		uint64_t hostRxReadyCycle(uint32_t _dspIndex, uint64_t _dspCycle) const;
		uint64_t hostCurrentCycle() const { return m_schedUcCyclesDone; }
		// Called by a DSP's host port bridge when the ColdFire has read that DSP's command vector register and
		// the host command was still outstanding. See skipHostCommandWait. Machine thread only.
		void noteHostCommandWait(const uint32_t _dspIndex) { m_hostCommandWaitHint = static_cast<uint8_t>(_dspIndex + 1); }
		// True once the inter-DSP link runs as block transfers, see mdblocklink.h. Machine thread only.
		bool isBlockLinkActive() const { return m_blockLink.active; }
		// Bursts the Monomachine block link has carried, see mmblocklink.h
		uint64_t getMmBlockLinkBursts() const { return m_mmBlockLink.bursts; }
		// Diagnostic snapshot. The caller must serialize with the machine thread,
		// as Device does for its other control-plane observations.
		TransportScorecard getTransportScorecard() noexcept;
		void recordInlineHdi08Run(uint32_t _dspIndex, uint64_t _startCycle,
			uint64_t _clampCycle, bool _workComplete) noexcept;
		// _direction: 0 = mixer -> producer, 1 = producer -> mixer
		void recordMdLinkPurge(size_t _purgedFrames, uint32_t _direction = 1) noexcept;

		// Mark the start of a Machinedrum DMA receive window. No-op for MM.
		void mdLinkWindowFlushed();

		bool sendMidi(const synthLib::SMidiEvent& _ev);
		// Audio-owner entry point: _ev.offset is relative to the next native block.
		// Host pad mapping and UART admission happen only at the resulting deadline.
		void retimeMidi(uint32_t _extraLatency);
		bool scheduleMidi(const synthLib::SMidiEvent& _ev, uint32_t _extraLatency);
		uint64_t scheduledMidiOverflowCount() const { return m_scheduledMidiOverflow.load(); }
		// Audio-thread-only producer path for small, already-encoded semantic
		// commands. Unlike sendMidi(), this never allocates or waits for space.
		bool trySendRealtimeMidi(const uint8_t* _bytes, size_t _count)
		{
			registerExternalInteraction();
			return m_realtimeMidiIn.tryPush(_bytes, _count);
		}
		template<size_t Count>
		bool trySendRealtimeMidi(const std::array<uint8_t, Count>& _bytes)
		{
			registerExternalInteraction();
			return m_realtimeMidiIn.tryPush(_bytes);
		}
		void readMidiOut(std::vector<synthLib::SMidiEvent>& _midiOut)
		{
			m_uc.readMidiOut(_midiOut, m_midiOutputNativeOrigin.load(std::memory_order_relaxed));
		}
		// Queue a validated file-sized stream for paced delivery through the
		// emulated MIDI UART. The caller must hold the owning Plugin device lock.
		bool startMidiSysexTransfer(PreparedMidiSysexTransfer& _transfer);
		bool resumeMidiSysexReceiveMode(uint32_t _transferId, size_t _step)
		{
			return m_midiSysexTransfer.resumeReceiveMode(_transferId, _step);
		}
		bool cancelMidiSysexTransfer(std::vector<uint8_t>& _retiredPayload)
		{
			return m_midiSysexTransfer.cancel(_retiredPayload);
		}
		bool retireMidiSysexTransferPayload(std::vector<uint8_t>& _retiredPayload)
		{
			return m_midiSysexTransfer.retirePayload(_retiredPayload);
		}
		MidiSysexTransferProgress getMidiSysexTransferProgress() const
		{
			return m_midiSysexTransfer.progress();
		}
		bool isMidiSysexTransferActive() const { return m_midiSysexTransfer.ownsMidiWire(); }
		// Diagnostic/control-plane observation. The caller must serialize with the
		// machine thread (the Plugin device lock does this in product code).
		bool isMidiIngressIdle() const
		{
			return !m_midiSysexTransfer.ownsMidiWire()
				&& m_midiInByteCursor == 0 && m_midiIn.empty()
				&& m_realtimeMidiIn.size() == 0
				&& m_uc.queuedMidiRxBytes() == 0;
		}
		// Queue a front-panel button/encoder event ([row][mask]). trySendPanelEvent is bounded,
		// thread-safe, allocation-free, and never waits; false reports that the FIFO
		// rejected the packet. Row state is retained for recovery, while pulse commands
		// are best effort and may be retried. Both outcomes are visible via telemetry.
		bool trySendPanelEvent(uint8_t _cmd, uint8_t _arg);
		void sendPanelEvent(uint8_t _cmd, uint8_t _arg)
		{
			(void)trySendPanelEvent(_cmd, _arg);
		}
		size_t getPendingPanelInputBytes() const;
		size_t getPanelInputOverflowCount() const;
		PanelInputQueueStatus getPanelInputStatus() const;

		const auto& getAudioOutputs() const { return m_audioOutputs; }
		const std::string& getRomFilename() const { return m_rom.getFilename(); }

		// Last complete front-panel value published by the emulation thread. Returning
		// by value prevents consumers from retaining a reference to live decoder state.
		FrontPanel getFrontPanelSnapshot() const { return m_frontPanelPublisher->read(); }
		bool tryGetFrontPanelSnapshot(FrontPanel& _panel) const
		{
			return m_frontPanelPublisher->tryRead(_panel);
		}

	private:
		friend class Device;
		friend struct DevicePreparedStateTestAccess;
		friend struct HostRxFirmwareTestAccess;
		friend struct MidiTimingTestAccess;
		// Transfer the live sample-flash image and its factory-capture bookkeeping
		// into a prepared cold-boot machine without copying their backing stores.
		bool exchangePersistentFlashState(Hardware& _other);
		// Prepared machines publish into a private queue while they boot. Rebinding
		// happens only while Device is exclusively locked, immediately before commit,
		// so the live SPSC publisher always has exactly one producer.
		void setFrontPanelPublisher(std::shared_ptr<FrontPanelPublisher> _publisher);

		void ensureBufferSize(uint32_t _frames);
		void updatePlusDriveConnection();
		void advancePlusDriveFormatWatch();
		void setHostAudioInputLatency(uint32_t _latency);
		void queueHostAudioInput(uint32_t _frames);
		void advanceFactoryFlashCapture();
		void serviceRamRecordingMode();
		void registerExternalInteraction();
		void pumpDsp2HostRequest();		// DSP2 HI08 HREQ -> ColdFire external IRQ4 (see .cpp)
		void onEssiCallbackMixer();		// master clock: advance the ESSI frame counter
		void pumpMidiIngress();

		const MachineModel m_model;
		Rom m_rom;
		const uint64_t m_firmwareFingerprint;
		bool m_factoryFlashInitializationExpected;
		bool m_plusDrivePresent = false;
		Microcontroller m_uc;
		std::atomic<bool> m_externalInteraction{false};
		std::atomic<bool> m_factoryFlashReady{false};
		std::atomic<bool> m_factoryFlashPreparationReady{false};
		std::atomic<bool> m_plusDriveFormatRebootPending{false};
		bool m_plusDriveFormatWatchDecided = false;
		bool m_plusDriveFormatWatchArmed = false;
		uint64_t m_plusDriveFormatWatchCommands = 0;
		uint64_t m_plusDriveFormatWatchCycle = 0;
		mutable std::mutex m_factoryFlashMutex;
		std::vector<uint8_t> m_factoryFlashCache;
		std::vector<uint8_t> m_factoryFlashBaseline;
		std::vector<uint8_t> m_pendingFlashImage;
		FlashSectorOverlay m_pendingFlashOverlay;
		std::vector<uint8_t> m_pendingPatchRam;
		std::atomic<bool> m_pendingFlashRestoreActive{false};
		std::atomic<bool> m_pendingFlashRestoreFailed{false};
		size_t m_factoryFlashCaptureOffset = 0;
		uint64_t m_factoryFlashCaptureFingerprint = 14695981039346656037ull;
		bool m_factoryFlashCaptureComplete = false;
		size_t m_pendingFlashSectorIndex = 0;
		FrontPanel m_frontPanel;	// writer-owned UART2 LCD/LED decoder
		std::shared_ptr<FrontPanelPublisher> m_frontPanelPublisher;
		TurboMidiTransfer m_midiSysexTransfer;
		Dsp m_dspMixer;		// index 0 = DSP1 (0x500000), receives the ring, drives the DAC
		Dsp m_dspProducer;	// index 1 = DSP2 (0x600000), produces voices into the ring
		RamRecordingMode m_ramRecordingMode = RamRecordingMode::Original;
		bool m_ramRecordingModePending = false;

		AudioOutputs m_audioOutputs;
		// Per-machine age of the last shallow link ring. This participates in the
		// MM stall-purge decision, so it must never be shared by concurrently
		// running Hardware instances (as it was when this lived as a static local).
		std::array<uint64_t, 2> m_linkLastShallow{};
#if MD_TRANSPORT_DIAGNOSTICS
		TransportScorecard m_transportScorecard;
#endif

		// Codec frames produced by the mixer.
		uint32_t m_esaiFrameIndex = 0;			// codec frames produced

		// ---------------------------------------------------------------------------------------
		// Deterministic interleave scheduler state. advance() maintains a shared machine clock in codec
		// frames and steps UC + both DSPs event-driven against it. Each DSP's cycle counter is
		// rate-locked to the clock from the frame it becomes runnable (origin latched here). See
		// advance() in mdhardware.cpp for the loop and timing constants.
		// ---------------------------------------------------------------------------------------
		bool     schedStep();					// one advance() event-loop iteration; false once all caught up
		double   schedDspFramePos(uint32_t _dspIndex);	// a runnable DSP's machine-frame position
		void     schedDrainCodecOutput();		// pop the mixer ESSI1 output ring so its TX never blocks
		void     schedCatchUpDspToDsp(uint32_t _consumer, uint32_t _producer);
		// Compact, preallocated host-facing storage keeps codec draining bounded.
		// Overflow retains the newest frames and is explicit telemetry; processAudio
		// trims the queue every callback so stale audio cannot accumulate between blocks.
		RealtimeHostAudioQueue m_schedHostAudio;
		std::atomic<uint64_t> m_schedHostAudioOverflow{0};
		std::atomic<uint64_t> m_schedHostAudioUnderflow{0};
		bool     m_schedHostAudioActive = false;	// retain drained frames for a host callback
		HostAudioOutputStream m_schedHostAudioStream;	// whether the codec stream plays, see mdhostaudioqueue.h
		bool     m_schedBoundedJit = true;		// cycle-bounded DSP background slices
		std::array<RealtimeHostAudioInputTimeline, 2> m_hostAudioInput;
		std::array<int64_t, 2> m_hostAudioInputClockOrigin{};
		std::array<uint64_t, 2> m_hostAudioInputNextRxIndex{};
		std::array<bool, 2> m_hostAudioInputClockInitialized{};
		// Counts are receiver-frame events; aggregate accessors sum both DSPs.
		std::array<std::atomic<uint64_t>, 2> m_hostAudioInputUnderflow{};
		std::array<std::atomic<uint64_t>, 2> m_hostAudioInputOverflow{};
		synthLib::TAudioInputs m_hostAudioInputSource{};
		uint32_t m_hostAudioInputSourceFrames = 0;
		uint32_t m_hostAudioInputSourceCursor = 0;
		uint32_t m_hostAudioInputLatency = 0;
		bool m_hostAudioInputLatencyInitialized = false;
		bool     m_schedInLinkDelivery = false;	// reentrancy guard for cross-DSP catch-up
		double   m_schedFramesTotal   = 0.0;	// machine-time target, accumulated codec frames
		uint64_t m_schedUcCyclesDone  = 0;		// UC cycles executed under the scheduler (processUC)
		uint32_t m_ucQuietSteps       = 0;		// instructions left before external input is polled again (processUC)

		// Host command wait skip. The Monomachine's ColdFire spins on a DSP's command vector register until the
		// DSP has taken the host command. While that DSP is ahead of the ColdFire in machine time, every poll
		// returns the same value and runs nothing; those iterations are accounted in one step.
		void     skipHostCommandWait(uint32_t _dspIndex, double _subTarget, uint64_t _clampStop);
		struct HostCommandWait
		{
			uint32_t pc = 0;
			uint32_t dsp = 0;
			uint64_t instruction = 0;
			uint64_t cycle = 0;
		};
		HostCommandWait m_hostCommandWait;			// the previous poll, to measure one iteration of the loop
		uint8_t  m_hostCommandWaitHint = 0;			// DSP index + 1 of a poll made by the instruction just executed
		bool     m_hostCommandWaitSkip = false;
		bool     m_hostCommandWaitStats = false;
		uint64_t m_hostCommandWaitSkips = 0;
		uint64_t m_hostCommandWaitSkippedIterations = 0;
		uint64_t m_ucInstructionCount = 0;			// ColdFire instructions executed by processUC

		// Instruction runs. After a full processUC pass has found every external source idle, the ColdFire
		// executes instructions back to back until something needs the per-instruction path again.
		bool     runUC(uint64_t _sliceStop);
		bool     m_ucRun = false;
		bool     m_ucRunStats = false;
		uint64_t m_ucRuns = 0;
		uint64_t m_ucRunInstructions = 0;
		uint32_t m_ucLastInstructionCycles = 0;		// cycles of the most recent one

		// Block link, see mdblocklink.h
		BlockLink m_blockLink;
		void blockLinkInstall();
		void blockLinkEngage();
		void blockLinkSchedulerStep();
		uint64_t blockLinkNow(uint32_t _dspIndex);
		void blockLinkMixerPin(dsp56k::TWord _level);
		bool blockLinkMixerDma(dsp56k::TWord _addr, dsp56k::TWord& _value, bool _write);
		bool blockLinkProducerDma(dsp56k::TWord _addr, dsp56k::TWord& _value, bool _write);
		void blockLinkDeliverHeld();
		void blockLinkDeliverReverse();

		// Exact skip of wait loops that poll a register (see Hardware::spinSkip in mdblocklink.cpp)
		struct SpinSkip
		{
			uint64_t cycles = 0, instructions = 0, deltaCycles = 0, deltaInstructions = 0;
			dsp56k::TWord value = 0, pc = 0;
			bool have = false;
			uint64_t reads = 0, skips = 0, skippedIterations = 0, skippedCycles = 0;
		};
		bool m_spinSkipEnabled = false;
		bool m_spinSkipStats = false;
		SpinSkip m_spinPin, m_spinDcr0, m_spinDdr0;
		// The Monomachine's wait loops (OS 1.32b): DSP1 on the codec output DMA pointer DSR1 at the block start
		// ($87) and mid-block ($17F), DSP2 on the codec input DMA pointer DDR0 ($18D) and on the block pin ($195)
		bool m_mmSpinSkip = false;
		SpinSkip m_spinMmBlockStart, m_spinMmMixerPhase, m_spinMmProducerPhase, m_spinMmPin;
		void mmSpinSkipInstall();
		bool mmSpinSkipProducerDma(dsp56k::TWord _addr, dsp56k::TWord& _value, bool _write);

		// Monomachine block link: the same idea for the Monomachine's one-way burst link, see mmblocklink.h
		MmBlockLink m_mmBlockLink;
		void mmBlockLinkInstall();
		void mmBlockLinkEngage();
		void mmBlockLinkReport() const;
		bool mmBlockLinkProducerDma(dsp56k::TWord _addr, dsp56k::TWord& _value, bool _write);
		void mmBlockLinkSendDone();
		void mmBlockLinkDeliver();
		void spinSkip(SpinSkip& _s, dsp56k::DSP& _dsp, dsp56k::TWord _loopPc, dsp56k::TWord _value, uint64_t _validUntilCycle);
		uint64_t m_mmBpSinceUcCycles[2] = {0,0};// MM backpressure: UC cycle+1 when a DSP's stall began (0 = none)
		bool     m_mdLinkRoeEngaged = false;	// latched at the first DMA4 receive window
		bool     m_mdLinkAwaitFresh = false;	// waits for DSP2's first word in a receive window
		bool     m_mdOnDemandRendezvousArmPending = false;
		bool     m_mdOnDemandRendezvousActive = false;
		bool     m_mdProducerPortCPending = false;
		dsp56k::TWord m_mdProducerPortCVisible = 0;
		dsp56k::TWord m_mdProducerPortCPendingLevel = 0;
		uint64_t m_mdLinkFlushEpoch = 0;
		uint64_t m_mdProducerPortCPendingEpoch = 0;
		uint64_t m_mdProducerPortCReleaseEpoch = 0;
		std::atomic<bool> m_mmLinkAwaitFresh{false};	// PDRC edge awaits DSP2's DMA reply
		std::atomic<uint64_t> m_mmLinkStrobeEpoch{0};	// cancels delivery after nested catch-up
		uint32_t m_mmLinkStrobeLevel = 2;		// mixer-context edge detector; 2 = no level observed yet
		// Monomachine block sync: DSP1's Port C bit 1 edges reach DSP2 at the DSP2 cycle matching DSP1's write,
		// not at whatever cycle DSP2 has reached when the scheduler runs that write.
		bool m_mmTimedSync = false;
		std::vector<std::pair<uint64_t, dsp56k::TWord>> m_mmSyncEdges;	// (DSP2 cycle, level), oldest first
		dsp56k::TWord m_mmSyncLevel = 0;
		uint64_t mmProducerCycleAtMixerNow();
		bool     m_schedDspOriginLatched[2] = { false, false };	// [0]=mixer/DSP1, [1]=producer/DSP2
		double   m_schedDspOriginFrame [2]  = { 0.0, 0.0 };		// machine-frame at runnable transition
		uint64_t m_schedDspOriginCycles[2]  = { 0, 0 };			// getCycles() at that transition
		uint64_t m_schedDspOriginUcCycles[2] = { 0, 0 };		// exact host clock at that transition
		std::atomic<bool> m_schedulerHostPumpDirty{true};
		// MIDI
		void pumpScheduledMidi();
		std::atomic<uint64_t> m_midiOutputNativeOrigin{0};
		ScheduledMidiQueue<16384> m_scheduledMidi;
		std::atomic<uint64_t> m_scheduledMidiOverflow{0};
		dsp56k::RingBuffer<synthLib::SMidiEvent, 16384, true> m_midiIn;
		size_t m_midiInByteCursor = 0;
		RealtimeMidiByteQueue<64> m_realtimeMidiIn;

		// Panel input events pending delivery to UART2 RX.
		PanelInputQueue m_panelIn;

	};
}
