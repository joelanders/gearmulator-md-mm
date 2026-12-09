#include "mdPluginProcessor.h"

#include "mdController.h"
#include "mdPluginEditorState.h"
#include "mdStandalonePlusDrivePersistence.h"
#include "mdStorageImage.h"

// ReSharper disable once CppUnusedIncludeDirective
#include "BinaryData.h"
#include "jucePluginLib/processorPropertiesInit.h"

#include "mdLib/mddevice.h"
#include "mdLib/mdplusdrive.h"
#include "mdLib/mdromloader.h"
#include "mdLib/mdstate.h"
#include "mdLib/mdpanel.h"

#include "synthLib/deviceException.h"
#include "synthLib/romLoader.h"

#include "baseLib/binarystream.h"

#include "juce_audio_utils/juce_audio_utils.h"
#include "juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h"

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

namespace
{
	synthLib::PerformanceReport::Context panelEventDetails(const synthLib::RealtimeEvent& _event)
	{
		using Kind = synthLib::RealtimeEventKind;
		if(_event.kind == Kind::HostTransport) return {};
		const auto model = static_cast<md::MachineModel>(_event.model);
		if(_event.command >= 0x20 && _event.command <= 0x25)
		{
			std::string down, up;
			for(unsigned i = 0; i <= static_cast<unsigned>(md::PanelControl::ClassicExtended); ++i)
			{
				const auto control = static_cast<md::PanelControl>(i);
				const auto packet = md::panelPacket(model, control);
				if(!packet || packet->row != _event.command) continue;
				auto& names = (_event.argument & packet->mask) ? down : up;
				if(!names.empty()) names += '|';
				names += md::panelControlName(control);
			}
			return {{"panelKind", "row_state"}, {"buttonsDown", down}, {"buttonsUp", up}};
		}
		for(unsigned i = 0; i <= static_cast<unsigned>(md::PanelEncoder::SoundSelection); ++i)
		{
			const auto encoder = static_cast<md::PanelEncoder>(i);
			const auto command = md::panelEncoderCommand(model, encoder);
			if(command && *command == _event.command)
				return {{"panelKind", "encoder"}, {"encoder", md::panelEncoderName(encoder)},
					{"steps", std::to_string(_event.argument < 128 ? static_cast<int>(_event.argument)
						: static_cast<int>(_event.argument) - 256)}};
		}
		return {{"panelKind", "unmapped_packet"}};
	}

	#if defined(MD_JUCEPLUGIN_MONOMACHINE)
	constexpr auto g_defaultModel = md::MachineModel::Monomachine;
	#else
	constexpr auto g_defaultModel = md::MachineModel::Machinedrum;
	#endif

	#ifndef GEARMULATOR_STANDALONE_PROFILE
	#define GEARMULATOR_STANDALONE_PROFILE ""
	#endif

	// A profile build (GEARMULATOR_STANDALONE_PROFILE in CMake) appends the profile to every name that locates
	// settings or data, so it never shares them with a normal build.
	std::string withProfile(const char* const _name)
	{
		const std::string profile = GEARMULATOR_STANDALONE_PROFILE;
		return profile.empty() ? std::string(_name) : std::string(_name) + " " + profile;
	}

	const char* productName(const md::MachineModel _model)
	{
		static const auto monomachine = withProfile("Gearmulator MM");
		static const auto machinedrum = withProfile("Gearmulator MD");
		return (_model == md::MachineModel::Monomachine ? monomachine : machinedrum).c_str();
	}

	const char* baseDataFolderName(const md::MachineModel _model)
	{
		return _model == md::MachineModel::Monomachine ? "Monomachine" : "Machinedrum";
	}

	const char* dataFolderName(const md::MachineModel _model)
	{
		static const auto monomachine = withProfile(baseDataFolderName(md::MachineModel::Monomachine));
		static const auto machinedrum = withProfile(baseDataFolderName(md::MachineModel::Machinedrum));
		return (_model == md::MachineModel::Monomachine ? monomachine : machinedrum).c_str();
	}

	juce::PropertiesFile::Options getOptions(const md::MachineModel _model,
		const bool _ephemeral)
	{
		juce::PropertiesFile::Options opts;
		const auto suffix = _model == md::MachineModel::Monomachine
			? "Monomachine" : "Machinedrum";
		opts.applicationName = _ephemeral
			? juce::String("DSP56300EmulatorMachineRackEditorIdentityTest_") + suffix
				+ "_" + juce::Uuid().toString()
			: juce::String(withProfile((std::string("DSP56300Emulator") + suffix).c_str()));
		opts.filenameSuffix = ".settings";
		opts.folderName = opts.applicationName;
		opts.osxLibrarySubFolder = "Application Support/" + opts.applicationName;
		opts.doNotSave = _ephemeral;
		if(_ephemeral)
			opts.millisecondsBeforeSaving = -1;
		return opts;
	}

	pluginLib::Processor::Properties makeProcessorProperties(const md::MachineModel _model)
	{
		const auto compiled = pluginLib::initProcessorProperties();
		return {
			productName(_model), compiled.vendor, compiled.isSynth,
			compiled.wantsMidiInput, compiled.producesMidiOut, compiled.isMidiEffect,
			_model == md::MachineModel::Monomachine ? "Tmno" : "Tmdr",
			compiled.lv2Uri, compiled.binaryData, dataFolderName(_model),
			{0}, {0, 2, 4}
		};
	}

}

namespace mdJucePlugin
{
	void AudioPluginAudioProcessor::saveChunkData(baseLib::BinaryStream& _stream)
	{
		jucePluginEditorLib::Processor::saveChunkData(_stream);
		if(m_model == md::MachineModel::Machinedrum)
		{
			baseLib::ChunkWriter chunk(_stream, "RAMF", 1);
			_stream.write(static_cast<uint8_t>(getRamRecordingMode()));
		}
		if(m_panelMidi)
		{
			const auto text = m_panelMidi->getProjectState();
			baseLib::ChunkWriter chunk(_stream, "PMID", 1);
			_stream.write(std::vector<uint8_t>(text.begin(), text.end()));
		}
		const auto& controller = dynamic_cast<const Controller&>(getController());
		const auto snapshot = controller.createAutomationSnapshot();
		if(!snapshot.empty())
		{
			baseLib::ChunkWriter chunk(_stream, "AUTO", 1);
			_stream.write(snapshot);
		}
	}

	void AudioPluginAudioProcessor::loadChunkData(baseLib::ChunkReader& _reader)
	{
		jucePluginEditorLib::Processor::loadChunkData(_reader);
		_reader.add("AUTO", 1, [this](baseLib::BinaryStream& _stream, uint32_t)
		{
			std::vector<uint8_t> snapshot;
			_stream.read(snapshot);
			auto& controller = dynamic_cast<Controller&>(getController());
			(void)controller.restoreAutomationSnapshot(snapshot);
		});
		_reader.add("PMID", 1, [this](baseLib::BinaryStream& _stream, uint32_t)
		{
			std::vector<uint8_t> text;
			_stream.read(text);
			if(m_panelMidi)
				m_panelMidi->setProjectState(std::string(text.begin(), text.end()));
		});
		// Keys held from MIDI belong to the session that is being replaced.
		if(m_panelMidi)
			m_panelMidi->requestReleaseAll();
		_reader.add("RAMF", 1, [this](baseLib::BinaryStream& _stream, uint32_t)
		{
			m_ramRecordingModeChunkSeen = true;
			const auto mode = static_cast<md::RamRecordingMode>(_stream.read<uint8_t>());
			if(mode == md::RamRecordingMode::Original
				|| mode == md::RamRecordingMode::CompleteTail)
				setRamRecordingMode(mode);
		});
	}

	bool AudioPluginAudioProcessor::loadCustomData(const std::vector<uint8_t>& _sourceBuffer)
	{
		// The standalone checkpoint, not JUCE's filterState, owns the standalone
		// +Drive once it exists. Preserve it across the filterState load.
		std::unique_lock<std::mutex> operationLock;
		uint64_t preservedEpoch = 0;
		uint64_t preservedGeneration = 0;
		bool preservedDirty = false;
		std::vector<uint8_t> preservedDrive;
		bool preserveStandaloneDrive = false;
		if(m_standalonePlusDrive)
		{
			operationLock = std::unique_lock<std::mutex>(m_storageLoadMutex);
			preserveStandaloneDrive = m_standalonePlusDrive->authoritative()
				&& capturePlusDrivePersistenceSnapshot(true, preservedEpoch,
					preservedGeneration, preservedDirty, preservedDrive);
		}

		{
			const std::lock_guard lock(m_firmwareMutex);
			m_missingFirmware.clear();
		}
		// A project saved before custom firmware existed, or one that names none, runs the official OS. Switching
		// before the chunks are read lets the device state restore into it.
		if(!_sourceBuffer.empty() && getFirmwareIndex() != 0 && !hasFirmwareChunk(_sourceBuffer))
			selectFirmware(0);

		const auto previous = getRamRecordingMode();
		m_ramRecordingModeChunkSeen = false;
		const bool result = jucePluginEditorLib::Processor::loadCustomData(_sourceBuffer);
		if(!result)
		{
			setRamRecordingMode(previous);
			return false;
		}
		if(m_model == md::MachineModel::Machinedrum && !m_ramRecordingModeChunkSeen)
			setRamRecordingMode(md::RamRecordingMode::Original);
		if(!m_standalonePlusDrive)
			return true;

		if(preserveStandaloneDrive)
		{
			bool missedBoot = false;
			const bool restored = getPlugin().withDeviceLocked(
				[&](synthLib::Device* const _device)
				{
					auto* const device = dynamic_cast<md::Device*>(_device);
					if(!device || !device->installPlusDrive(preservedDrive, preservedDirty))
						return false;
					missedBoot = device->getHardware().isPlusDriveConnected()
						&& device->getHardware().hasFirmwareStarted();
					return true;
				});
			if(!restored)
			{
				m_standalonePlusDrive->blockWrites(
					"Standalone state loaded, but its authoritative +Drive could not be restored");
				return false;
			}
			if(preservedDirty)
				m_standalonePlusDrive->requestFlush();
			operationLock.unlock();
			if(missedBoot)
				rebootForPlusDrive();
		}
		else
		{
			// First launch after upgrading from alpha.7/alpha.8: when no dedicated
			// checkpoint exists, adopt a +Drive carried by filterState exactly once.
			m_standalonePlusDrive->requestFlush(true);
		}
		return true;
	}

	AudioPluginAudioProcessor::AudioPluginAudioProcessor()
		: AudioPluginAudioProcessor(g_defaultModel)
	{
	}

	md::MachineModel AudioPluginAudioProcessor::getCompiledProductModel()
	{
		return g_defaultModel;
	}

	bool AudioPluginAudioProcessor::hasEmbeddedProductResource(const std::string_view _filename)
	{
		return pluginLib::Processor::findResource(
			makeProcessorProperties(g_defaultModel).binaryData, std::string(_filename)).has_value();
	}

	juce::File AudioPluginAudioProcessor::getInstalledFactoryStorageImage() const
	{
		return juce::File(juce::String::fromUTF8(getDataFolder().c_str()))
			.getChildFile("nvram").getChildFile("mm-factory-live3-be.bin");
	}

	juce::File AudioPluginAudioProcessor::getStorageRecoveryImage() const
	{
		return juce::File(juce::String::fromUTF8(getDataFolder().c_str()))
			.getChildFile("nvram").getChildFile("mm-storage-recovery.bin");
	}

	bool AudioPluginAudioProcessor::loadStorageImage(const juce::File& _source,
		juce::String& _result)
	{
		_result.clear();
		if(m_model != md::MachineModel::Monomachine)
		{
			_result = "Storage images are only supported by Gearmulator MM";
			return false;
		}

		std::unique_lock operationLock(m_storageLoadMutex, std::try_to_lock);
		if(!operationLock.owns_lock())
		{
			_result = "Another storage image is already being loaded";
			return false;
		}

		const auto recovery = getStorageRecoveryImage();
		const auto sourceTarget = _source.isSymbolicLink()
			? _source.getLinkedTarget() : _source;
		const auto recoveryTarget = recovery.isSymbolicLink()
			? recovery.getLinkedTarget() : recovery;
		// Reading the complete source before touching recovery intentionally permits
		// selecting the recovery image itself. That operation becomes an A/B swap:
		// the saved bytes are activated and the previously live bytes become recovery.
		// A symlink to recovery has the same deliberate swap semantics. A hard link
		// remains immutable because atomic promotion replaces only recovery's name.
		const bool restoringRecovery = _source == recovery || sourceTarget == recoveryTarget;

		std::vector<uint8_t> replacementBytes;
		juce::String ioError;
		if(!storageImage::readExact(_source, replacementBytes, ioError))
		{
			_result = "Storage was not changed. " + ioError;
			return false;
		}

		std::vector<uint8_t> replacementState;
		if(!md::encodeState(replacementState, replacementBytes,
			md::MachineModel::Monomachine, synthLib::StateTypeGlobal))
		{
			_result = "Storage was not changed. The image could not be prepared";
			return false;
		}

		std::shared_ptr<const md::Device::PreparationContext> preparationContext;
		bool stateRestorePending = false;
		getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			if(auto* const device = dynamic_cast<md::Device*>(_device);
				device && device->getModel() == md::MachineModel::Monomachine)
			{
				stateRestorePending = device->isProjectStateRestorePending();
				if(!stateRestorePending)
					preparationContext = device->getPreparationContext();
			}
		});
		if(!preparationContext)
		{
			_result = stateRestorePending
				? "Storage was not changed. Finish loading the project state first"
				: "Storage was not changed. The machine is not using a local device";
			return false;
		}

		// Hardware construction is intentionally outside the Plugin lock. The live
		// machine continues processing while the replacement validates and boots.
		auto prepared = md::Device::prepareState(preparationContext, replacementState,
			synthLib::StateTypeGlobal);
		if(!prepared)
		{
			_result = "Storage was not changed. The machine rejected the image";
			return false;
		}

		// Capture the recovery point as late as possible, but perform all file I/O
		// after releasing the realtime Plugin lock.
		std::vector<uint8_t> previousBytes;
		const bool captured = getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device || device->getPreparationContext() != preparationContext
					|| device->isProjectStateRestorePending())
					return false;
				previousBytes = device->getHardware().copyPatchRam();
				return previousBytes.size() == md::g_patchRamStateSize;
			});
		if(!captured)
		{
			_result = "Storage was not changed. The machine changed while the image was preparing";
			return false;
		}

		// Always replace the recovery directory entry itself. Following a recovery
		// symlink for writes could modify an otherwise read-only source image outside
		// the product data folder, contrary to the storage selector's safety promise.
		juce::String commitError;
		const bool committed = storageImage::installRecoveryThenCommit(
			recovery, previousBytes,
			[&]
			{
				return getPlugin().withDeviceLocked(
					[&](synthLib::Device* const _device)
					{
						auto* const device = dynamic_cast<md::Device*>(_device);
						if(!device
							|| device->getPreparationContext() != preparationContext
							|| device->isProjectStateRestorePending())
						{
							commitError = "The machine changed before the final reboot.";
							return false;
						}

						// File I/O deliberately happens outside this lock. Refuse the
						// exchange if firmware or panel input changed battery-backed
						// storage in that interval; otherwise those newer bytes would
						// exist in neither the replacement nor its recovery image.
						if(device->getHardware().copyPatchRam() != previousBytes)
						{
							commitError = "Live storage was edited while the replacement was preparing; try again.";
							return false;
						}
						return device->commitPreparedState(*prepared);
					});
			}, ioError);
		if(!committed)
		{
			_result = "Storage was not changed. ";
			if(commitError.isNotEmpty())
				_result += commitError + " ";
			_result += ioError;
			return false;
		}

		// Successful commit leaves the retired Hardware in prepared. Destroy it only
		// after releasing the Plugin lock, then refresh every controller view.
		prepared.reset();
		if(hasController())
			getController().onStateLoaded();

		_result = restoringRecovery
			? "Previous storage restored; the machine rebooted. The storage that was active is now the recovery image at "
				+ recovery.getFullPathName()
			: "Storage image loaded; the machine rebooted. Previous storage was saved to "
				+ recovery.getFullPathName();
		return true;
	}

	bool AudioPluginAudioProcessor::rebootWithPlusDrive(
		const std::vector<uint8_t>* const _replacement, const juce::String& _operation,
		juce::String& _result)
	{
		_result.clear();
		if(m_model != md::MachineModel::Machinedrum)
		{
			_result = "+Drive operations are only supported by Gearmulator MD";
			return false;
		}
		if(_replacement && (_replacement->size() > md::g_plusDriveMaxSerializedBytes
			|| _replacement->empty() || !md::PlusDrive::validateStorage(*_replacement)))
		{
			_result = "The replacement is not a valid bounded sparse +Drive image";
			return false;
		}
		if(_replacement && m_standalonePlusDrive && !m_standalonePlusDrive->ownsWriter())
		{
			_result = "Another standalone instance owns the persistent +Drive. This instance cannot replace it";
			return false;
		}
		std::unique_lock operationLock(m_storageLoadMutex, std::try_to_lock);
		if(!operationLock.owns_lock())
		{
			_result = "Another machine-storage operation is already running";
			return false;
		}

		md::Device* liveDevice = nullptr;
		uint64_t liveEpoch = 0;
		bool busy = false;
		std::vector<uint8_t> originalState;
		md::FactoryFlashSnapshot factoryFlash;
		std::shared_ptr<const md::Device::PreparationContext> preparationContext;
		const bool captured = getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device || device->getModel() != md::MachineModel::Machinedrum
					|| !device->isValid())
					return false;
				// A pending restore or first-run initialization is followed by its own
				// reboot. Replacing the machine underneath it could lose either.
				if(device->isProjectStateRestorePending()
					|| device->getHardware().isFactoryFlashInitializationExpected())
				{
					busy = true;
					return false;
				}
				liveDevice = device;
				liveEpoch = device->hardwareEpoch();
				preparationContext = device->getPreparationContext();
				(void)device->getHardware().copyFactoryFlashSnapshot(factoryFlash);
				return device->getState(originalState, synthLib::StateTypeGlobal);
			});
		if(!captured || !preparationContext)
		{
			_result = _operation + " was not applied. " + (busy
				? "Wait until the Machinedrum has finished starting or loading the project"
				: "The local Machinedrum state could not be captured");
			return false;
		}

		// All encoding, validation and Hardware construction stays outside the
		// Plugin lock. The live machine keeps running meanwhile.
		auto replacementState = originalState;
		if(_replacement && !md::replacePlusDriveState(replacementState, *_replacement))
		{
			_result = _operation + " was not applied. The current project state could not accept the +Drive image";
			return false;
		}
		std::string prepareError;
		auto prepared = md::Device::prepareState(preparationContext, replacementState,
			synthLib::StateTypeGlobal, factoryFlash, &prepareError);
		if(!prepared)
		{
			_result = _operation + " was not applied. " + juce::String(prepareError);
			return false;
		}

		juce::String commitError;
		const bool committed = getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(device != liveDevice || !device || device->hardwareEpoch() != liveEpoch)
				{
					commitError = "The machine changed while the replacement was preparing";
					return false;
				}
				std::vector<uint8_t> currentState;
				if(!device->getState(currentState, synthLib::StateTypeGlobal)
					|| currentState != originalState)
				{
					commitError = "Machine storage was edited while the replacement was preparing; try again";
					return false;
				}
				return device->commitPreparedState(*prepared);
			});
		// A successful commit leaves the retired Hardware here. Release it only
		// after the Plugin lock has been dropped.
		prepared.reset();
		if(!committed)
		{
			_result = _operation + " was not applied. " + commitError;
			return false;
		}
		if(hasController())
			getController().onStateLoaded();
		updateHostDisplay(juce::AudioProcessorListener::ChangeDetails()
			.withNonParameterStateChanged(true));
		if(_replacement && m_standalonePlusDrive)
			m_standalonePlusDrive->allowReplacementAndFlush();
		_result = _operation + " applied; the Machinedrum rebooted";
		return true;
	}

	bool AudioPluginAudioProcessor::importPlusDriveImage(const juce::File& _source,
		juce::String& _result)
	{
		std::vector<uint8_t> replacement;
		if(!storageImage::readPlusDrive(_source, replacement, _result))
			return false;
		return rebootWithPlusDrive(&replacement,
			"+Drive image '" + _source.getFileName() + "'", _result);
	}

	bool AudioPluginAudioProcessor::exportPlusDriveImage(const juce::File& _target,
		juce::String& _result)
	{
		_result.clear();
		if(m_model != md::MachineModel::Machinedrum)
		{
			_result = "+Drive images are only supported by Gearmulator MD";
			return false;
		}
		std::unique_lock operationLock(m_storageLoadMutex, std::try_to_lock);
		if(!operationLock.owns_lock())
		{
			_result = "Another machine-storage operation is already running";
			return false;
		}
		std::vector<uint8_t> data;
		const bool captured = getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device || device->getModel() != md::MachineModel::Machinedrum)
					return false;
				data = device->getHardware().copyPlusDriveData();
				return true;
			});
		if(!captured)
		{
			_result = "The local +Drive could not be captured";
			return false;
		}
		if(data.empty())
		{
			_result = "No +Drive is connected. Create or import one first";
			return false;
		}
		if(!storageImage::writePlusDriveAtomically(_target, data, _result))
			return false;
		_result = "+Drive image exported atomically to " + _target.getFullPathName();
		return true;
	}

	bool AudioPluginAudioProcessor::resetPlusDrive(juce::String& _result)
	{
		const auto blank = md::PlusDrive().copyStorage();
		return rebootWithPlusDrive(&blank, "Blank +Drive", _result);
	}

	bool AudioPluginAudioProcessor::rebootMachinedrum(juce::String& _result)
	{
		return rebootWithPlusDrive(nullptr, "Reboot", _result);
	}

	juce::String AudioPluginAudioProcessor::getPlusDrivePersistenceStatus() const
	{
		return m_standalonePlusDrive
			? m_standalonePlusDrive->status()
			: "Project-owned +Drive; saved with the host project";
	}

	void AudioPluginAudioProcessor::initializeStandalonePlusDrivePersistence()
	{
		if(m_model != md::MachineModel::Machinedrum
			|| (wrapperType != juce::AudioProcessor::wrapperType_Standalone
				&& m_standalonePlusDriveFile == juce::File()))
			return;
		const auto file = m_standalonePlusDriveFile != juce::File()
			? m_standalonePlusDriveFile
			: juce::File(juce::String::fromUTF8(getDataFolder().c_str()))
				.getChildFile("nvram").getChildFile("md-plusdrive-standalone-v1.mdpd");
		m_standalonePlusDrive = std::make_unique<StandalonePlusDrivePersistence>(
			file, m_storageLoadMutex,
			[this](const bool _includeData,
				StandalonePlusDrivePersistence::Snapshot& _snapshot)
			{
				return capturePlusDrivePersistenceSnapshot(_includeData,
					_snapshot.hardwareEpoch, _snapshot.generation, _snapshot.dirty,
					_snapshot.data);
			},
			[this](const uint64_t _epoch, const uint64_t _generation)
			{
				acknowledgePlusDrivePersistence(_epoch, _generation);
			});
		const auto started = m_standalonePlusDrive->start();
		if(!started.hasInitialImage)
			return;
		const bool installed = getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->installPlusDrive(started.initialImage, false);
			});
		if(!installed)
		{
			m_standalonePlusDrive->blockWrites(
				"The standalone +Drive checkpoint was valid but could not be installed");
			return;
		}
		const bool missedBoot = getPlugin().withDeviceLocked(
			[](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->getHardware().isPlusDriveConnected()
					&& device->getHardware().hasFirmwareStarted();
			});
		if(missedBoot)
			rebootForPlusDrive();
	}

	void AudioPluginAudioProcessor::rebootForPlusDrive()
	{
		juce::String result;
		if(!rebootMachinedrum(result))
			std::fprintf(stderr, "[MD] +Drive reboot failed: %s\n", result.toRawUTF8());
	}

	bool AudioPluginAudioProcessor::capturePlusDrivePersistenceSnapshot(
		const bool _includeData, uint64_t& _epoch, uint64_t& _generation,
		bool& _dirty, std::vector<uint8_t>& _data)
	{
		return getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				// Nothing to checkpoint while no +Drive is connected, or while a
				// restore has not yet exposed its final machine.
				if(!device || device->getModel() != md::MachineModel::Machinedrum
					|| device->isProjectStateRestorePending()
					|| !device->getHardware().hasPlusDrive())
					return false;
				auto& hardware = device->getHardware();
				_epoch = device->hardwareEpoch();
				_generation = hardware.plusDriveGeneration();
				_dirty = hardware.plusDriveDirty();
				if(_includeData)
					_data = hardware.copyPlusDriveData();
				return true;
			});
	}

	void AudioPluginAudioProcessor::acknowledgePlusDrivePersistence(
		const uint64_t _epoch, const uint64_t _generation)
	{
		getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			if(device && device->getModel() == md::MachineModel::Machinedrum
				&& device->hardwareEpoch() == _epoch)
				device->getHardware().markPlusDrivePersisted(_generation);
		});
	}

	AudioPluginAudioProcessor::AudioPluginAudioProcessor(const md::MachineModel _model)
		: AudioPluginAudioProcessor(_model, std::vector<uint8_t>{})
	{
	}

	AudioPluginAudioProcessor::AudioPluginAudioProcessor(const md::MachineModel _model,
		const bool _allowMcpServer)
		: AudioPluginAudioProcessor(_model, std::vector<uint8_t>{}, _allowMcpServer)
	{
	}

	AudioPluginAudioProcessor::AudioPluginAudioProcessor(const md::MachineModel _model,
		std::vector<uint8_t> _initialPatchRam, const bool _allowMcpServer) :
		AudioPluginAudioProcessor(_model, std::move(_initialPatchRam), _allowMcpServer, false)
	{
	}

	AudioPluginAudioProcessor::AudioPluginAudioProcessor(const md::MachineModel _model,
		EphemeralConfig _config, const bool _allowMcpServer) :
		AudioPluginAudioProcessor(_model, std::vector<uint8_t>{}, _allowMcpServer, true,
			std::move(_config.deviceHomePath), std::move(_config.standalonePlusDriveFile),
			std::move(_config.rescueFolder), std::move(_config.firmwareFolder))
	{
	}

	AudioPluginAudioProcessor::AudioPluginAudioProcessor(const md::MachineModel _model,
		std::vector<uint8_t> _initialPatchRam, const bool _allowMcpServer,
		const bool _ephemeralConfig,
		std::optional<std::string> _deviceHomePath,
		juce::File _standalonePlusDriveFile,
		std::optional<std::string> _rescueFolder,
		std::optional<std::string> _firmwareFolder) :
		Processor(createBusesProperties(),
			getOptions(_model, _ephemeralConfig), makeProcessorProperties(_model),
			_allowMcpServer, _ephemeralConfig
				? jucePluginEditorLib::Processor::ConfigMode::Ephemeral
				: jucePluginEditorLib::Processor::ConfigMode::Persistent)
		, m_model(_model)
		, m_initialPatchRam(std::move(_initialPatchRam))
		, m_deviceHomePath(std::move(_deviceHomePath))
		, m_standalonePlusDriveFile(std::move(_standalonePlusDriveFile))
		, m_rescueFolder(_ephemeralConfig ? std::move(_rescueFolder)
			: std::optional<std::string>(getDataFolder() + "rescued-projects"))
	{
		// A profile build keeps its own data folder, but finds firmware in the normal build's roms folder too.
		if(*GEARMULATOR_STANDALONE_PROFILE)
		{
			const auto normalRoms = juce::File(juce::String::fromUTF8(getDataFolder().c_str())).getParentDirectory()
				.getChildFile(baseDataFolderName(_model)).getChildFile("roms");
			synthLib::RomLoader::addSearchPath(normalRoms.getFullPathName().toStdString() + "/");
		}
		initializeFirmwareImages(_ephemeralConfig ? _firmwareFolder
			: std::optional<std::string>(getDataFolder() + "firmware"));
		if(m_model == md::MachineModel::Machinedrum)
			m_ramRecordingMode.store(
				static_cast<uint8_t>(md::RamRecordingMode::CompleteTail),
				std::memory_order_relaxed);
		// The hardware-width skins need more than the generic 100% default. Keep
		// the migration within a laptop desktop; the editor window restores this
		// configured scale after the standalone host's placeholder-size pass.
		constexpr auto scaleMigrationKey = "hardwarePanelScaleV4";
		constexpr auto readablePanelScale = 130;
		constexpr auto undersizedPanelScale = 120;
		if (!getConfig().getBoolValue(scaleMigrationKey, false))
		{
			if (!getConfig().containsKey("scale")
				|| getConfig().getDoubleValue("scale", 100) < undersizedPanelScale)
				getConfig().setValue("scale", readablePanelScale);

			getConfig().setValue(scaleMigrationKey, true);
			getConfig().saveIfNeeded();
		}

		getController();
		setRamRecordingMode(getRamRecordingMode());
		const auto latencyBlocks = getConfig().getIntValue("latencyBlocks", static_cast<int>(getPlugin().getLatencyBlocks()));
		Processor::setLatencyBlocks(latencyBlocks);
		initializeStandalonePlusDrivePersistence();
		m_startupDiagnosticsEnabled = !_ephemeralConfig
			&& juce::JUCEApplicationBase::isStandaloneApp();
		if(m_startupDiagnosticsEnabled)
		{
			const auto folder = performanceDiagnosticsFolder();
			if(folder.createDirectory().wasOk())
			{
				m_startupDiagnosticsFile = folder.getChildFile("standalone-startup-last.log");
				m_startupDiagnosticsFile.deleteFile();
				m_startupDiagnosticsStartMilliseconds
					= juce::Time::getMillisecondCounterHiRes();
				m_startupDiagnosticsFile.appendText(
					"time=" + juce::Time::getCurrentTime().toISO8601(true)
					+ " model=" + productName(m_model)
					+ " revision=" + juce::String(MDMM_DIAGNOSTICS_REVISION) + "\n");
			}
			else
				m_startupDiagnosticsEnabled = false;
		}
		if(m_model == md::MachineModel::Machinedrum || m_startupDiagnosticsEnabled)
			startTimer(250);
		m_performanceReport = std::make_unique<synthLib::PerformanceReport>(
			getPlugin().getRealtimeInstrumentation(), panelEventDetails);
		// The environment switch is also useful in hosts without an open editor.
		if(getPlugin().getRealtimeInstrumentation().isEnabled())
			setPerformanceDiagnosticsEnabled(true);
		// Test instances keep their bindings in memory only.
		m_panelMidi = std::make_unique<panelMidi::Service>(m_model, _ephemeralConfig ? std::string()
			: juce::File(getDataFolder()).getChildFile(m_model == md::MachineModel::Monomachine
				? "panelMidi_Monomachine.txt" : "panelMidi_Machinedrum.txt").getFullPathName().toStdString(),
			m_panelRows, [this](const uint8_t _command, const uint8_t _argument)
			{
				return sendPanelEvent(_command, _argument);
			});
		m_computerKeyboard = std::make_unique<computerKeyboard::Map>(m_model, _ephemeralConfig ? std::string()
			: juce::File(getDataFolder()).getChildFile(m_model == md::MachineModel::Monomachine
				? "computerKeyboard_Monomachine.txt" : "computerKeyboard_Machinedrum.txt").getFullPathName().toStdString());
	}

	bool AudioPluginAudioProcessor::consumeMidiInput(const synthLib::SMidiEvent& _ev)
	{
		if(!m_panelMidi)
			return false;
		// Parameter MIDI Learn comes first. This runs where the translator itself
		// does, from the same addMidiEvent call.
		bool reserved = false;
		if(auto* const translator = getMidiLearnTranslator())
		{
			if(translator->isLearning())
				return false;
			reserved = translator->getPreset().findMapping(_ev) != nullptr;
		}
		return m_panelMidi->intercept(_ev.a, _ev.b, _ev.c, reserved);
	}

	bool AudioPluginAudioProcessor::sendPanelEvent(const uint8_t _command, const uint8_t _argument)
	{
		auto& plugin = getPlugin();
		auto& diagnostics = plugin.getRealtimeInstrumentation();
		const auto model = static_cast<uint32_t>(m_model);
		const auto token = diagnostics.beginPanelInput(model, _command, _argument);
		const auto accepted = plugin.withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device)
					return false;
				return device->sendPanelEvent(_command, _argument);
			});
		diagnostics.endPanelInput(token, model, _command, _argument, accepted);
		return accepted;
	}

	juce::AudioProcessor::BusesProperties AudioPluginAudioProcessor::createBusesProperties()
	{
		// Match the established Gearmulator bus model: plug-in hosts may enable the
		// two auxiliary stereo buses, while JUCE Standalone deliberately disables
		// non-main buses and opens the physical device as stereo. Keeping one stable
		// topology also removes wrapper-dependent construction from the processor.
		return BusesProperties()
			.withInput("Input A/B", juce::AudioChannelSet::stereo(), true)
			.withOutput("Main A/B", juce::AudioChannelSet::stereo(), true)
			.withOutput("Out C/D", juce::AudioChannelSet::stereo(), false)
			.withOutput("Out E/F", juce::AudioChannelSet::stereo(), false);
	}

	AudioPluginAudioProcessor::~AudioPluginAudioProcessor()
	{
		m_firmwareJobCancel = true;
		if(m_firmwareJob.joinable())
			m_firmwareJob.join();
		stopTimer();
		// Final standalone checkpoint flush while the device still exists.
		if(m_standalonePlusDrive)
			m_standalonePlusDrive->stop();
		m_standalonePlusDrive.reset();
		m_performanceReport.reset();
		destroyEditorState();
	}

	juce::File AudioPluginAudioProcessor::performanceDiagnosticsFolder() const
	{
		return juce::File(getDataFolder()).getChildFile("logs");
	}

	bool AudioPluginAudioProcessor::performanceDiagnosticsActive() const
	{
		if(!m_performanceReport) return false;
		const auto status = m_performanceReport->status();
		return status == synthLib::PerformanceReport::Status::Starting
			|| status == synthLib::PerformanceReport::Status::Recording;
	}

	std::string AudioPluginAudioProcessor::performanceDiagnosticsStatus() const
	{
		if(m_performanceFolderError) return "Could not create the logs folder.";
		if(!m_performanceReport) return "Off";
		using Status = synthLib::PerformanceReport::Status;
		switch(m_performanceReport->status())
		{
		case Status::Starting: return "Starting performance capture...";
		case Status::Recording: return "Recording performance diagnostics (maximum 10 minutes / 8 MiB).";
		case Status::Stopped: return "Capture saved. Open the logs folder to share the report.";
		case Status::LimitReached: return "Capture limit reached. Report saved; recording is off.";
		case Status::Error: return "Could not write the performance report. Check free space and folder permissions.";
		case Status::Idle: return "Off";
		}
		return "Off";
	}

	void AudioPluginAudioProcessor::setPerformanceDiagnosticsEnabled(const bool _enabled)
	{
		if(!m_performanceReport) return;
		if(!_enabled) { m_performanceReport->stop(); return; }
		if(performanceDiagnosticsActive()) return;
		m_performanceFolderError = performanceDiagnosticsFolder().createDirectory().failed();
		if(m_performanceFolderError)
		{
			getPlugin().getRealtimeInstrumentation().setEnabled(false);
			return;
		}
		m_performanceReportFile = performanceDiagnosticsFolder().getChildFile(
			"performance-" + juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S")
			+ "-" + juce::Uuid().toString() + ".jsonl");
		synthLib::PerformanceReport::Context context{
			{"product", getProductName()},
			{"version", JucePlugin_VersionString},
			{"revision", MDMM_DIAGNOSTICS_REVISION},
			{"started", juce::Time::getCurrentTime().toISO8601(true).toStdString()},
			{"host", juce::PluginHostType().getHostDescription()},
			{"format", juce::AudioProcessor::getWrapperTypeDescription(wrapperType)},
			{"os", juce::SystemStats::getOperatingSystemName().toStdString()},
			{"cpu", juce::SystemStats::getCpuModel().toStdString()},
			{"cpu_vendor", juce::SystemStats::getCpuVendor().toStdString()},
			{"logical_cpus", std::to_string(juce::SystemStats::getNumCpus())},
			{"cpu_mhz", std::to_string(juce::SystemStats::getCpuSpeedInMegahertz())},
			#if JUCE_ARM
			{"architecture", "arm"},
#else
			{"architecture", "x86"},
#endif
			{"pointer_bits", std::to_string(sizeof(void*) * 8)},
			{"resampler_modes", "0=Legacy,1=MameHq,2=MameLofi"},
			{"notes", "Nested timings are inclusive. JIT values are counts, not compilation durations. Deadline overruns are estimates, not host xrun reports. MIDI counts contain no payload."}
		};
		m_performanceReport->start(m_performanceReportFile.getFullPathName().toStdString(), std::move(context));
	}

	bool AudioPluginAudioProcessor::isBusesLayoutSupported(
		const BusesLayout& _layout) const
	{
		if(_layout.inputBuses.size() != 1)
			return false;
		const auto input = _layout.getMainInputChannelSet();
		if(input != juce::AudioChannelSet::disabled()
			&& input != juce::AudioChannelSet::stereo())
			return false;

		if(_layout.outputBuses.size() != 3
			|| _layout.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
			return false;

		for(int bus = 1; bus < _layout.outputBuses.size(); ++bus)
		{
			const auto channels = _layout.getChannelSet(false, bus);
			if(channels != juce::AudioChannelSet::disabled()
				&& channels != juce::AudioChannelSet::stereo())
				return false;
		}
		return true;
	}
	bool AudioPluginAudioProcessor::serviceFactoryInitialization()
	{
		if(m_model != md::MachineModel::Machinedrum)
			return false;

		enum class State { Waiting, Ready, NotNeeded };
		auto state = State::NotNeeded;
		md::Device* liveDevice = nullptr;
		uint64_t liveEpoch = 0;
		std::vector<uint8_t> originalState;
		std::string cacheFilename;
		md::FactoryFlashSnapshot factoryFlash;
		std::string cacheError;
		std::shared_ptr<const md::Device::PreparationContext> preparationContext;
		getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			if(!device || device->getModel() != md::MachineModel::Machinedrum
				|| !device->isValid())
				return;
			if(device->isProjectStateRestorePending())
			{
				state = State::Waiting;
				return;
			}
			auto& hardware = device->getHardware();
			if(!hardware.isFactoryFlashInitializationExpected())
				return;
			state = hardware.isFactoryFlashReadyForReboot()
				? State::Ready : State::Waiting;
			if(state != State::Ready)
				return;

			liveDevice = device;
			liveEpoch = device->hardwareEpoch();
			preparationContext = device->getPreparationContext();
			if(hardware.isFactoryFlashCacheReady())
				(void)device->captureFactoryFlashCachePersistence(cacheFilename,
					factoryFlash, cacheError);
			if(!device->getState(originalState, synthLib::StateTypeGlobal))
				state = State::Waiting;
		});

		if(state == State::NotNeeded)
		{
			startTimer(1000);
			return false;
		}
		if(state != State::Ready || !preparationContext || !liveDevice)
		{
			startTimer(250);
			return false;
		}

		// Full-image cache encoding, filesystem promotion, and replacement
		// construction stay outside synthLib::Plugin's process/device lock.
		if(!md::Device::materializeFactoryFlashCache(factoryFlash,
			preparationContext, cacheError))
			std::fprintf(stderr, "[MD] %s\n", cacheError.c_str());
		else if(!factoryFlash.cache.empty()
			&& !md::Device::writeFactoryFlashCachePersistence(cacheFilename,
				factoryFlash.cache, cacheError))
			std::fprintf(stderr, "[MD] %s\n", cacheError.c_str());

		auto prepared = md::Device::prepareState(preparationContext, originalState,
			synthLib::StateTypeGlobal, factoryFlash);
		if(!prepared)
		{
			startTimer(2000);
			return false;
		}

		const bool committed = getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(device != liveDevice || !device
					|| device->hardwareEpoch() != liveEpoch)
					return false;
				std::vector<uint8_t> currentState;
				if(!device->getState(currentState, synthLib::StateTypeGlobal)
					|| currentState != originalState)
					return false;
				return device->commitPreparedState(*prepared);
			});
		// A successful commit leaves the retired Hardware here. Release it only
		// after the process/device lock has been dropped.
		prepared.reset();
		if(!committed)
		{
			startTimer(2000);
			return false;
		}
		if(hasController())
			getController().onStateLoaded();
		updateHostDisplay(juce::AudioProcessorListener::ChangeDetails()
			.withNonParameterStateChanged(true));
		std::fprintf(stderr,
			"[MD] factory flash preparation complete; rebooted in process\n");
		startTimer(1000);
		return true;
	}

	bool AudioPluginAudioProcessor::serviceDeferredStateRestore()
	{
		if(m_model != md::MachineModel::Machinedrum)
			return false;
		md::Device* liveDevice = nullptr;
		uint64_t liveEpoch = 0;
		uint64_t generation = 0;
		std::unique_ptr<md::Device::PreparedState> validated;
		getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			if(!device || device->getModel() != md::MachineModel::Machinedrum)
				return;
			liveDevice = device;
			liveEpoch = device->hardwareEpoch();
			validated = device->takeFinishedDeferredState(generation);
		});
		if(!validated)
			return false;

		// A failed baseline check never touched the live Hardware. Drop only the
		// isolated candidate and leave the current machine running.
		auto prepared = md::Device::makeDeferredStateReboot(*validated);
		if(!prepared)
		{
			const std::string error =
				"The deferred project state failed validation; the live machine was not changed.";
			getPlugin().withDeviceLocked(
				[&](synthLib::Device* const _device)
				{
					auto* const device = dynamic_cast<md::Device*>(_device);
					if(device == liveDevice && device
						&& device->hardwareEpoch() == liveEpoch)
						(void)device->rejectDeferredStateRestore(generation, error);
				});
			validated.reset();
			return false;
		}

		std::string cacheFilename;
		md::FactoryFlashSnapshot factoryFlash;
		std::string cacheError;
		std::shared_ptr<const md::Device::PreparationContext> preparationContext;
		const bool committed = getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(device != liveDevice || !device
					|| device->hardwareEpoch() != liveEpoch
					|| device->deferredStateGeneration() != generation)
					return false;
				if(!device->commitDeferredStateRestore(*prepared, generation))
					return false;
				preparationContext = device->getPreparationContext();
				(void)device->captureFactoryFlashCachePersistence(cacheFilename,
					factoryFlash, cacheError);
				return true;
			});
		prepared.reset();
		validated.reset();
		if(!committed)
			return false;
		if(!md::Device::materializeFactoryFlashCache(factoryFlash,
			preparationContext, cacheError))
			std::fprintf(stderr, "[MD] %s\n", cacheError.c_str());
		else if(!factoryFlash.cache.empty()
			&& !md::Device::writeFactoryFlashCachePersistence(cacheFilename,
				factoryFlash.cache, cacheError))
			std::fprintf(stderr, "[MD] %s\n", cacheError.c_str());
		if(hasController())
			getController().onStateLoaded();
		updateHostDisplay(juce::AudioProcessorListener::ChangeDetails()
			.withNonParameterStateChanged(true));
		std::fprintf(stderr,
			"[MD] deferred project state validated and rebooted in process\n");
		return true;
	}

	bool AudioPluginAudioProcessor::serviceStateRestoreFailure()
	{
		uint64_t generation = 0;
		std::string error;
		getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			if(!device || device->projectStateRestoreStatus()
				!= md::Device::ProjectStateRestoreStatus::Failed)
				return;
			generation = device->deferredStateGeneration();
			error = device->projectStateRestoreError();
		});
		if(error.empty() || generation == m_reportedRestoreFailureGeneration)
			return false;
		m_reportedRestoreFailureGeneration = generation;
		if(const auto missing = getMissingFirmware(); !missing.empty())
			error = "This project runs the custom firmware " + missing + ", which is not installed here. Install it on "
				"the Firmware page of the settings, then load the project again.\n\n" + error;
		if(std::string rescued; rescueUnloadedState(generation, rescued))
			error += "\n\nThe project that could not be loaded was kept in " + rescued + ", so it is not lost.";
		reportProjectStateRestoreFailure(error);
		return true;
	}

	bool AudioPluginAudioProcessor::rescueUnloadedState(const uint64_t _generation, std::string& _path)
	{
		const std::lock_guard lock(m_incomingStateMutex);
		if(m_rescuedGeneration == _generation)
		{
			_path = m_rescuedProjectPath;
			return !_path.empty();
		}
		if(m_incomingState.empty() || !m_rescueFolder)
			return false;
		const auto folder = juce::File(juce::String::fromUTF8(m_rescueFolder->c_str()));
		if(!folder.createDirectory())
			return false;
		// Written in the format getStateInformation produces, so it can be loaded back as a project.
		const auto file = folder.getChildFile(juce::String(std::string(productName(m_model)))
			+ " " + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S") + ".state")
			.getNonexistentSibling();
		if(!file.replaceWithData(m_incomingState.data(), m_incomingState.size()))
			return false;
		m_rescuedGeneration = _generation;
		m_rescuedProjectPath = file.getFullPathName().toStdString();
		_path = m_rescuedProjectPath;
		std::fprintf(stderr, "[MD] kept the project that failed to load in %s\n", _path.c_str());
		return true;
	}

	std::string AudioPluginAudioProcessor::getRescuedProjectPath() const
	{
		const std::lock_guard lock(m_incomingStateMutex);
		return m_rescuedProjectPath;
	}

	void AudioPluginAudioProcessor::setStateInformation(const void* const _data, const int _sizeInBytes)
	{
		if(_data && _sizeInBytes > 0)
		{
			const std::lock_guard lock(m_incomingStateMutex);
			const auto* const bytes = static_cast<const uint8_t*>(_data);
			m_incomingState.assign(bytes, bytes + _sizeInBytes);
		}
		Processor::setStateInformation(_data, _sizeInBytes);
	}

	void AudioPluginAudioProcessor::getStateInformation(juce::MemoryBlock& _destData)
	{
		bool running = false;
		bool loaded = false;
		std::optional<uint64_t> failedGeneration;
		getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			running = device && device->isValid();
			if(!running)
				return;
			const auto status = device->projectStateRestoreStatus();
			loaded = status == md::Device::ProjectStateRestoreStatus::Idle;
			if(status == md::Device::ProjectStateRestoreStatus::Failed)
				failedGeneration = device->deferredStateGeneration();
		});
		// Once the project is running, what the machine holds is newer than the copy handed in.
		if(loaded)
		{
			const std::lock_guard lock(m_incomingStateMutex);
			m_incomingState.clear();
			m_incomingState.shrink_to_fit();
		}

		// A failed project is kept before this save replaces it with what is running now, even if the
		// window closes before the error message had a chance to appear.
		if(failedGeneration)
		{
			std::string rescued;
			rescueUnloadedState(*failedGeneration, rescued);
		}
		if(!running)
		{
			const std::lock_guard lock(m_incomingStateMutex);
			if(!m_incomingState.empty())
			{
				_destData.append(m_incomingState.data(), m_incomingState.size());
				return;
			}
		}
		Processor::getStateInformation(_destData);
	}

	bool AudioPluginAudioProcessor::serviceProjectStateRestore()
	{
		if(serviceDeferredStateRestore())
			return true;
		return serviceStateRestoreFailure();
	}

	std::string AudioPluginAudioProcessor::getProjectStateRestoreError()
	{
		return getPlugin().withDeviceLocked([](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			return device ? device->projectStateRestoreError() : std::string{};
		});
	}

	void AudioPluginAudioProcessor::reportProjectStateRestoreFailure(
		const std::string& _error)
	{
		std::fprintf(stderr, "[MD] %s\n", _error.c_str());
		updateHostDisplay(juce::AudioProcessorListener::ChangeDetails()
			.withNonParameterStateChanged(true));
		if(getActiveEditor())
			juce::NativeMessageBox::showMessageBoxAsync(
				juce::MessageBoxIconType::WarningIcon,
				std::string(productName(m_model)) + " state restore", _error);
	}

	void AudioPluginAudioProcessor::recordStandaloneStartupDiagnostics()
	{
		if(!m_startupDiagnosticsEnabled)
			return;
		const auto elapsed = juce::Time::getMillisecondCounterHiRes()
			- m_startupDiagnosticsStartMilliseconds;
		if(elapsed > 20000.0)
		{
			m_startupDiagnosticsEnabled = false;
			return;
		}

		auto* const holder = juce::StandalonePluginHolder::getInstance();
		auto* const audioDevice = holder
			? holder->deviceManager.getCurrentAudioDevice() : nullptr;
		uint64_t cycles = 0;
		uint64_t epoch = 0;
		uint32_t pixels = 0;
		uint32_t panelBytes = 0;
		uint32_t tileWrites = 0;
		getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			if(!device)
				return;
			const auto panel = device->getHardware().getFrontPanelSnapshot();
			cycles = device->getHardware().hostCurrentCycle();
			epoch = device->hardwareEpoch();
			pixels = panel.countLitPixels();
			panelBytes = panel.getByteCount();
			tileWrites = panel.getTileWriteCount();
		});

		juce::String line;
		line << "ms=" << static_cast<int64_t>(elapsed)
			<< " device=" << static_cast<int>(audioDevice != nullptr)
			<< " playing=" << static_cast<int>(audioDevice && audioDevice->isPlaying())
			<< " cycles=" << static_cast<int64_t>(cycles)
			<< " epoch=" << static_cast<int64_t>(epoch)
			<< " pixels=" << static_cast<int64_t>(pixels)
			<< " panelBytes=" << static_cast<int64_t>(panelBytes)
			<< " tileWrites=" << static_cast<int64_t>(tileWrites)
			<< " editor=" << static_cast<int>(getActiveEditor() != nullptr) << "\n";
		m_startupDiagnosticsFile.appendText(line);
	}

	void AudioPluginAudioProcessor::timerCallback()
	{
		recordStandaloneStartupDiagnostics();
		if(serviceProjectStateRestore())
			return;
		if(serviceFactoryInitialization())
			return;
		(void)serviceFormattedPlusDriveReboot();
	}

	bool AudioPluginAudioProcessor::serviceFormattedPlusDriveReboot()
	{
		if(m_model != md::MachineModel::Machinedrum)
			return false;
		const bool pending = getPlugin().withDeviceLocked([](synthLib::Device* const _device)
		{
			const auto* const device = dynamic_cast<const md::Device*>(_device);
			return device && device->isValid() && !device->isProjectStateRestorePending()
				&& device->getHardware().isPlusDriveFormatRebootPending();
		});
		if(!pending)
			return false;
		// The firmware finished formatting a blank +Drive and waits at PLEASE REBOOT for a
		// power cycle a plug-in user cannot give it. Reboot the way the Reboot action does.
		juce::String result;
		const bool rebooted = rebootWithPlusDrive(nullptr, "Reboot after +Drive format", result);
		std::fprintf(stderr, "[MD] %s\n", result.toRawUTF8());
		return rebooted;
	}

	jucePluginEditorLib::PluginEditorState* AudioPluginAudioProcessor::createEditorState()
	{
		return new PluginEditorState(*this);
	}

	synthLib::Device* AudioPluginAudioProcessor::createDevice()
	{
		synthLib::DeviceCreateParams params;
		return newDevice(params);
	}

	synthLib::Device* AudioPluginAudioProcessor::newDevice(const synthLib::DeviceCreateParams& _params)
	{
		// The model and home path always come from this processor; the remaining fields from the caller
		synthLib::DeviceCreateParams params = _params;
		params.customData = md::deviceCustomData(m_model);
		params.homePath = m_deviceHomePath ? *m_deviceHomePath : getDataFolder();

		const auto missingRom = [this]
		{
			return synthLib::DeviceException(synthLib::DeviceError::FirmwareMissing,
				std::string("A ") + productName(m_model) +
				" firmware rom (8 MB .bin) is required, but was not found.\n\n"
				"Do NOT discuss firmware or ROMs in Discord. "
				"Do not request or share files or download links, "
				"or ask for help obtaining or installing firmware.");
		};

		// The firmware selected, and what a switch to it hands over: the image built already and the memory of
		// the machine that runs now.
		const auto index = getFirmwareIndex();
		std::string firmwareId;
		std::shared_ptr<const std::vector<uint8_t>> image;
		std::vector<uint8_t> carriedState;
		{
			const std::lock_guard lock(m_firmwareMutex);
			if(index < m_firmwareIds.size())
				firmwareId = m_firmwareIds[index];
			if(m_firmwareSwitchIndex && *m_firmwareSwitchIndex == index)
			{
				image = m_firmwareSwitchImage;
				carriedState = std::move(m_firmwareSwitchState);
				m_firmwareSwitchIndex.reset();
				m_firmwareSwitchImage.reset();
				m_firmwareSwitchState.clear();
			}
		}
		if(!firmwareId.empty())
		{
			if(!image)
			{
				const auto official = md::RomLoader::findROM(m_model);
				if(!official.isValid())
					throw missingRom();
				std::string error;
				image = m_firmwareStore->image(firmwareId, official.data(), error);
				if(!image)
					throw synthLib::DeviceException(synthLib::DeviceError::FirmwareMissing,
						"The custom firmware " + firmwareId + " could not be prepared.\n\n" + error);
			}
			params.romData = *image;
			params.romName = firmwareId;
		}
		else
		{
			image.reset();
		}

		auto d = std::make_unique<md::Device>(params, m_initialPatchRam);
		if(!d->isValid())
			throw missingRom();
		// The machine falls back to the official image if it does not take the one passed in.
		const auto running = d->getHardware().firmwareFingerprint();
		if(image && running != md::RomLoader::fingerprint(*image))
			throw synthLib::DeviceException(synthLib::DeviceError::FirmwareMissing,
				"The custom firmware " + firmwareId + " was not accepted by the emulated machine.");
		if(!carriedState.empty() && !d->setState(carriedState, synthLib::StateTypeGlobal))
			throw synthLib::DeviceException(synthLib::DeviceError::Unknown,
				"The memory of the machine could not be carried over to the new firmware.");
		{
			const std::lock_guard lock(m_firmwareMutex);
			// The state of a machine with other firmware does not restore into this one: a firmware switch brings
			// its own (above), a project load restores the project's next.
			if(m_runningFirmwareFingerprint && *m_runningFirmwareFingerprint != running)
				d->skipNextHandedOverState();
			m_runningFirmwareFingerprint = running;
			m_firmwareImage = image;
		}
		d->setRamRecordingMode(getRamRecordingMode());
		return d.release();
	}

	void AudioPluginAudioProcessor::initializeFirmwareImages(const std::optional<std::string>& _folder)
	{
		m_firmwareStore = std::make_unique<customFirmware::Store>(_folder
			? juce::File(juce::String::fromUTF8(_folder->c_str())) : juce::File(), m_model);
		std::vector<std::string> names{m_model == md::MachineModel::Monomachine
			? "Official OS 1.32b" : "Official OS 1.63"};
		{
			const std::lock_guard lock(m_firmwareMutex);
			m_firmwareIds = {std::string()};
			for(const auto& installed : m_firmwareStore->list())
			{
				m_firmwareIds.push_back(installed.name);
				names.push_back(installed.name);
			}
		}

		// The package name and the fingerprint of the image: the name finds the firmware, the fingerprint is
		// there to tell a rebuilt image from the one the project ran.
		FirmwareChunk chunk{"ROM ", 1,
			[this](baseLib::BinaryStream& _stream, const uint32_t _index)
			{
				std::string id;
				uint64_t fingerprint = 0;
				{
					const std::lock_guard lock(m_firmwareMutex);
					if(_index < m_firmwareIds.size())
						id = m_firmwareIds[_index];
					if(m_runningFirmwareFingerprint)
						fingerprint = *m_runningFirmwareFingerprint;
				}
				_stream.write(id);
				_stream.write(fingerprint);
			},
			[this](baseLib::BinaryStream& _stream, uint32_t) -> std::optional<uint32_t>
			{
				const auto id = _stream.readString();
				(void)_stream.read<uint64_t>();
				// Installed by another instance meanwhile, perhaps.
				refreshInstalledFirmware();
				const std::lock_guard lock(m_firmwareMutex);
				const auto it = std::find(m_firmwareIds.begin(), m_firmwareIds.end(), id);
				if(it != m_firmwareIds.end())
					return static_cast<uint32_t>(it - m_firmwareIds.begin());
				m_missingFirmware = id;
				return std::nullopt;
			}};
		setFirmwareImages(std::move(names), std::move(chunk));
	}

	bool AudioPluginAudioProcessor::hasFirmwareChunk(const std::vector<uint8_t>& _sourceBuffer) const
	{
		// The size of the oldest state, which holds two gains and no chunks.
		if(_sourceBuffer.size() <= sizeof(float) * 2 + sizeof(uint32_t))
			return false;
		bool found = false;
		baseLib::BinaryStream stream(_sourceBuffer);
		baseLib::ChunkReader reader(stream);
		reader.add("ROM ", std::numeric_limits<uint32_t>::max(), [&found](baseLib::BinaryStream&, uint32_t)
		{
			found = true;
		});
		(void)reader.tryRead();
		return found;
	}

	std::vector<std::string> AudioPluginAudioProcessor::getFirmwareIds() const
	{
		const std::lock_guard lock(m_firmwareMutex);
		return m_firmwareIds;
	}

	void AudioPluginAudioProcessor::refreshInstalledFirmware()
	{
		std::vector<std::string> added;
		{
			const std::lock_guard lock(m_firmwareMutex);
			for(const auto& installed : m_firmwareStore->list())
			{
				if(std::find(m_firmwareIds.begin(), m_firmwareIds.end(), installed.name) != m_firmwareIds.end())
					continue;
				m_firmwareIds.push_back(installed.name);
				added.push_back(installed.name);
			}
		}
		addFirmwareImages(std::move(added));
	}

	std::vector<uint8_t> AudioPluginAudioProcessor::getOfficialFirmwareImage() const
	{
		const auto rom = md::RomLoader::findROM(m_model);
		return rom.isValid() ? rom.data() : std::vector<uint8_t>{};
	}

	std::string AudioPluginAudioProcessor::getMissingFirmware() const
	{
		const std::lock_guard lock(m_firmwareMutex);
		return m_missingFirmware;
	}

	bool AudioPluginAudioProcessor::startFirmwareJob(std::function<void(const std::atomic<bool>& _cancel)> _job)
	{
		if(m_firmwareJobRunning.load())
			return false;
		if(m_firmwareJob.joinable())
			m_firmwareJob.join();
		m_firmwareJobRunning = true;
		m_firmwareJob = std::thread([this, job = std::move(_job)]
		{
			try
			{
				job(m_firmwareJobCancel);
			}
			catch(...)
			{
			}
			m_firmwareJobRunning = false;
		});
		return true;
	}

	bool AudioPluginAudioProcessor::switchFirmware(const uint32_t _index,
		std::shared_ptr<const std::vector<uint8_t>> _image, std::string& _result)
	{
		_result.clear();
		const auto ids = getFirmwareIds();
		const auto names = getFirmwareNames();
		if(_index >= ids.size() || _index >= names.size())
		{
			_result = "That firmware is not installed.";
			return false;
		}
		const auto current = getFirmwareIndex();
		if(_index == current)
			return true;
		const auto currentName = current < names.size() ? names[current] : std::string("the current firmware");

		std::unique_lock operationLock(m_storageLoadMutex, std::try_to_lock);
		if(!operationLock.owns_lock())
		{
			_result = "Another machine operation is still running. Try again once it has finished.";
			return false;
		}

		// The image to switch to.
		std::shared_ptr<const std::vector<uint8_t>> target = _index ? std::move(_image) : nullptr;
		if(!target)
		{
			auto official = getOfficialFirmwareImage();
			if(official.empty())
			{
				_result = "The official firmware image was not found.";
				return false;
			}
			if(_index == 0)
			{
				target = std::make_shared<const std::vector<uint8_t>>(std::move(official));
			}
			else
			{
				std::string error;
				target = m_firmwareStore->image(ids[_index], official, error);
				if(!target)
				{
					_result = error;
					return false;
				}
			}
		}

		// The project as it is now, in a file that loads back as a project.
		std::string backup;
		if(m_rescueFolder)
		{
			juce::MemoryBlock state;
			getStateInformation(state);
			const auto folder = juce::File(juce::String::fromUTF8(m_rescueFolder->c_str()));
			const auto file = folder.getChildFile(juce::String(std::string(productName(m_model)))
				+ " before firmware switch " + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S") + ".state")
				.getNonexistentSibling();
			if(state.isEmpty() || !folder.createDirectory() || !file.replaceWithData(state.getData(), state.getSize()))
			{
				_result = "The project could not be backed up to " + folder.getFullPathName().toStdString()
					+ ", so the firmware was not switched.";
				return false;
			}
			backup = file.getFullPathName().toStdString();
		}

		std::vector<uint8_t> carried;
		std::string error;
		const bool encoded = getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
		{
			auto* const device = dynamic_cast<md::Device*>(_device);
			if(!device || !device->isValid())
			{
				error = "The machine is not running.";
				return false;
			}
			if(device->getHardware().isFactoryFlashInitializationExpected())
			{
				error = "Wait until the machine has finished starting.";
				return false;
			}
			return device->encodeFirmwareMigrationState(carried, *target, error);
		});
		if(!encoded)
		{
			_result = error;
			return false;
		}

		{
			const std::lock_guard lock(m_firmwareMutex);
			m_firmwareSwitchIndex = _index;
			m_firmwareSwitchImage = _index ? target : nullptr;
			m_firmwareSwitchState = std::move(carried);
		}
		const bool switched = selectFirmware(_index);
		{
			const std::lock_guard lock(m_firmwareMutex);
			m_firmwareSwitchIndex.reset();
			m_firmwareSwitchImage.reset();
			m_firmwareSwitchState.clear();
		}
		if(!switched)
		{
			_result = "The firmware was not switched. The machine still runs " + currentName + ".";
			return false;
		}
		_result = "The machine now runs " + names[_index] + ".";
		if(!backup.empty())
			_result += " The project as it was before is kept in " + backup + ".";
		return true;
	}

	void AudioPluginAudioProcessor::setRamRecordingMode(md::RamRecordingMode _mode)
	{
		if(m_model != md::MachineModel::Machinedrum)
			_mode = md::RamRecordingMode::Original;
		m_ramRecordingMode.store(static_cast<uint8_t>(_mode), std::memory_order_relaxed);
		getPlugin().withDeviceLocked([_mode](synthLib::Device* const _device)
		{
			if(auto* const device = dynamic_cast<md::Device*>(_device))
				device->setRamRecordingMode(_mode);
		});
	}

	bool AudioPluginAudioProcessor::isRamRecordingModeAvailable()
	{
		if(m_model != md::MachineModel::Machinedrum)
			return false;
		return getPlugin().withDeviceLocked([](synthLib::Device* const _device)
		{
			const auto* const device = dynamic_cast<const md::Device*>(_device);
			return device && device->supportsRamRecordingMode();
		});
	}

	void AudioPluginAudioProcessor::getRemoteDeviceParams(synthLib::DeviceCreateParams& _params) const
	{
		Processor::getRemoteDeviceParams(_params);
		_params.customData = md::deviceCustomData(m_model);

		{
			const std::lock_guard lock(m_firmwareMutex);
			const auto index = getFirmwareIndex();
			if(m_firmwareImage && index < m_firmwareIds.size() && !m_firmwareIds[index].empty())
			{
				_params.romData = *m_firmwareImage;
				_params.romName = m_firmwareIds[index];
				return;
			}
		}

		auto rom = md::RomLoader::findROM(m_model);

		if(rom.isValid())
		{
			_params.romData.assign(rom.data().begin(), rom.data().end());
			_params.romName = rom.getFilename();
		}
	}

	pluginLib::Controller* AudioPluginAudioProcessor::createController()
	{
		return new mdJucePlugin::Controller(*this);
	}
}
