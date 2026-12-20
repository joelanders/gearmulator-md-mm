#pragma once

#include "jucePluginEditorLib/pluginProcessor.h"
#include "mdComputerKeyboard.h"
#include "mdPanelMidiService.h"
#include "mdLib/mdtypes.h"
#include "synthLib/performanceReport.h"

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <mutex>
#include <vector>

namespace mdJucePlugin
{
	class StandalonePlusDrivePersistence;

	class AudioPluginAudioProcessor : public jucePluginEditorLib::Processor,
		private juce::Timer
	{
	public:
		struct EphemeralConfig final
		{
			// Tests may explicitly isolate the emulated machine from persistent
			// factory/storage caches. A disengaged value preserves normal discovery;
			// an engaged empty value disables the device home path entirely.
			std::optional<std::string> deviceHomePath;
			// Tests may route the standalone +Drive checkpoint into an isolated
			// directory, which also enables standalone persistence outside the
			// Standalone wrapper. Production leaves this empty.
			juce::File standalonePlusDriveFile;
			// Where a project that fails to load is kept. Ephemeral instances without one keep none.
			std::optional<std::string> rescueFolder;
		};

	    AudioPluginAudioProcessor();
		explicit AudioPluginAudioProcessor(md::MachineModel _model);
		AudioPluginAudioProcessor(md::MachineModel _model, bool _allowMcpServer);
		AudioPluginAudioProcessor(md::MachineModel _model, EphemeralConfig,
			bool _allowMcpServer = false);
		AudioPluginAudioProcessor(md::MachineModel _model,
			std::vector<uint8_t> _initialPatchRam, bool _allowMcpServer = true);
	    ~AudioPluginAudioProcessor() override;

		md::MachineModel getModel() const { return m_model; }
		static md::MachineModel getCompiledProductModel();
		static bool hasEmbeddedProductResource(std::string_view _filename);
		juce::File getInstalledFactoryStorageImage() const;
		juce::File getStorageRecoveryImage() const;
		bool loadStorageImage(const juce::File& _source, juce::String& _result);
		bool importPlusDriveImage(const juce::File& _source, juce::String& _result);
		bool exportPlusDriveImage(const juce::File& _target, juce::String& _result);
		bool resetPlusDrive(juce::String& _result);
		bool rebootMachinedrum(juce::String& _result);
		juce::String getPlusDrivePersistenceStatus() const;
		bool serviceFactoryInitialization();
		bool serviceFormattedPlusDriveReboot();
		bool serviceProjectStateRestore();
		std::string getProjectStateRestoreError();
		void setPerformanceDiagnosticsEnabled(bool _enabled);
		bool performanceDiagnosticsActive() const;
		std::string performanceDiagnosticsStatus() const;
		juce::File performanceDiagnosticsFolder() const;
		juce::File performanceDiagnosticsFile() const { return m_performanceReportFile; }
		void setRamRecordingMode(md::RamRecordingMode _mode);
		md::RamRecordingMode getRamRecordingMode() const
		{
			return static_cast<md::RamRecordingMode>(
				m_ramRecordingMode.load(std::memory_order_relaxed));
		}
		bool isRamRecordingModeAvailable();

	    jucePluginEditorLib::PluginEditorState* createEditorState() override;
	    synthLib::Device* createDevice() override;
	    synthLib::Device* newDevice(const synthLib::DeviceCreateParams& _params) override;
		void getRemoteDeviceParams(synthLib::DeviceCreateParams& _params) const override;

	    pluginLib::Controller* createController() override;
		void saveChunkData(baseLib::BinaryStream& _stream) override;
		void loadChunkData(baseLib::ChunkReader& _reader) override;
		bool loadCustomData(const std::vector<uint8_t>& _sourceBuffer) override;

		// Bindings that drive the front panel from this instance's MIDI input.
		panelMidi::Service& getPanelMidi() { return *m_panelMidi; }
		// The computer keys the user learned for this machine. Message thread only.
		computerKeyboard::Map& getComputerKeyboard() { return *m_computerKeyboard; }
		bool consumeMidiInput(const synthLib::SMidiEvent& _ev) override;

		// Panel row state shared by the editor (mouse) and panel MIDI. Message
		// thread only.
		md::PanelRowMixer& getPanelRows() { return m_panelRows; }
		// Sends one panel packet to the emulated machine. False if not accepted.
		bool sendPanelEvent(uint8_t _command, uint8_t _argument);

		// The pattern board's view, saved with the project: which tracks are open and what each shows, as
		// SequencerModel::saveTracks writes it. The board hands it in as it changes; a project that is loaded brings
		// its own (or none) and moves boardTracksLoads(), which tells the board to take it.
		std::string getBoardTracks() const;
		void setBoardTracks(std::string _text);
		void restoreBoardTracks(std::string _text);
		uint32_t boardTracksLoads() const { return m_boardTracksLoads.load(std::memory_order_acquire); }

		// Saving never overwrites a project that did not load. While no machine is running (no
		// firmware, for example) the project that was handed in is saved back unchanged, and one that
		// fails to load is first written to a rescue file, named in the error message.
		void getStateInformation(juce::MemoryBlock& _destData) override;
		void setStateInformation(const void* _data, int _sizeInBytes) override;
		// The rescue file written for the last project that failed to load, or empty.
		std::string getRescuedProjectPath() const;

	private:
		static BusesProperties createBusesProperties();
		bool isBusesLayoutSupported(const BusesLayout& _layout) const override;
		AudioPluginAudioProcessor(md::MachineModel _model,
			std::vector<uint8_t> _initialPatchRam, bool _allowMcpServer,
			bool _ephemeralConfig,
			std::optional<std::string> _deviceHomePath = std::nullopt,
			juce::File _standalonePlusDriveFile = {},
			std::optional<std::string> _rescueFolder = std::nullopt);
		// Prepare a cold reboot of the live Machinedrum from its own project state,
		// optionally with a replacement +Drive, then commit it only if nothing
		// changed meanwhile.
		bool rebootWithPlusDrive(const std::vector<uint8_t>* _replacement,
			const juce::String& _operation, juce::String& _result);
		void initializeStandalonePlusDrivePersistence();
		// Cold-reboot when a +Drive was installed after the firmware had booted.
		void rebootForPlusDrive();
		bool capturePlusDrivePersistenceSnapshot(bool _includeData,
			uint64_t& _epoch, uint64_t& _generation, bool& _dirty,
			std::vector<uint8_t>& _data);
		void acknowledgePlusDrivePersistence(uint64_t _epoch, uint64_t _generation);
		bool serviceDeferredStateRestore();
		bool serviceStateRestoreFailure();
		void recordStandaloneStartupDiagnostics();
		void reportProjectStateRestoreFailure(const std::string& _error);
		// Writes the project handed in by setStateInformation to a rescue file, once per failed restore.
		bool rescueUnloadedState(uint64_t _generation, std::string& _path);
		void timerCallback() override;

		std::unique_ptr<synthLib::PerformanceReport> m_performanceReport;
		juce::File m_performanceReportFile;
		bool m_performanceFolderError = false;
		const md::MachineModel m_model;
		const std::vector<uint8_t> m_initialPatchRam;
		const std::optional<std::string> m_deviceHomePath;
		const juce::File m_standalonePlusDriveFile;
		std::mutex m_storageLoadMutex;
		std::unique_ptr<StandalonePlusDrivePersistence> m_standalonePlusDrive;
		uint64_t m_reportedRestoreFailureGeneration = 0;
		const std::optional<std::string> m_rescueFolder;
		mutable std::mutex m_incomingStateMutex;
		std::vector<uint8_t> m_incomingState;			// the last project handed to setStateInformation
		std::optional<uint64_t> m_rescuedGeneration;	// restore generation the rescue file belongs to
		std::string m_rescuedProjectPath;
		juce::File m_startupDiagnosticsFile;
		double m_startupDiagnosticsStartMilliseconds = 0.0;
		bool m_startupDiagnosticsEnabled = false;
		std::atomic<uint8_t> m_ramRecordingMode{
			static_cast<uint8_t>(md::RamRecordingMode::Original)};
		bool m_ramRecordingModeChunkSeen = false;
		md::PanelRowMixer m_panelRows;
		mutable std::mutex m_boardTracksMutex;
		std::string m_boardTracks;
		std::atomic<uint32_t> m_boardTracksLoads{0};
		std::unique_ptr<panelMidi::Service> m_panelMidi;
		std::unique_ptr<computerKeyboard::Map> m_computerKeyboard;
		JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioPluginAudioProcessor)
	};
}
