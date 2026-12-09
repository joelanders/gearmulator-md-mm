// Manual acceptance test for custom firmware in the plug-in processor, with real firmware and emuyia's packages:
// installs a package, switches the running machine to it and back, and checks that projects stay with their
// firmware: one saved on custom firmware reloads on it, is refused and kept where the firmware is missing, and
// projects of the official OS, old ones without a firmware choice included, switch the machine back.
//
//   GEARMULATOR_MD_FIRMWARE_BIN=<MD 1.63 image> GEARMULATOR_MM_FIRMWARE_BIN=<MM 1.32b image>
//   mdCustomFirmwareTest <package.patch.zip>...
//   mdCustomFirmwareTest --github		fetches emuyia's release lists and installs the newest package of each
//									machine into a temporary folder (network access)
//
// No firmware or package is bundled; without them the test is skipped.

#include "mdPluginProcessor.h"
#include "mdLib/mddevice.h"
#include "mdLib/mdhardware.h"
#include "mdLib/mdromloader.h"
#include "baseLib/binarystream.h"
#include "juce_audio_utils/juce_audio_utils.h"
#include "synthLib/romLoader.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
	using RestoreStatus = md::Device::ProjectStateRestoreStatus;

	void require(const bool _condition, const std::string& _message)
	{
		if(!_condition)
			throw std::runtime_error(_message);
	}

	std::vector<uint8_t> readFile(const juce::File& _file)
	{
		juce::MemoryBlock block;
		require(_file.loadFileAsData(block), "could not read " + _file.getFullPathName().toStdString());
		const auto* bytes = static_cast<const uint8_t*>(block.getData());
		return {bytes, bytes + block.getSize()};
	}

	md::MachineModel packageModel(const std::vector<uint8_t>& _zip)
	{
		juce::MemoryInputStream input(_zip.data(), _zip.size(), false);
		juce::ZipFile zip(input);
		const auto index = zip.getIndexOfFileName("manifest.json");
		require(index >= 0, "the package has no manifest.json");
		const std::unique_ptr<juce::InputStream> stream(zip.createStreamForEntry(index));
		require(stream != nullptr, "the package's manifest could not be read");
		const auto manifest = juce::JSON::parse(stream->readEntireStreamAsString());
		return manifest["device"].toString() == "machinedrum" ? md::MachineModel::Machinedrum
			: md::MachineModel::Monomachine;
	}

	// The MIDI chunk alone, as a project saved before custom firmware existed holds it.
	std::vector<uint8_t> withoutFirmwareChunk(const std::vector<uint8_t>& _project)
	{
		baseLib::BinaryStream outer(_project);
		const auto magic = outer.readString();
		const auto version = outer.read<uint32_t>();
		std::vector<uint8_t> customData;
		outer.read(customData);

		std::vector<uint8_t> midi;
		bool found = false;
		baseLib::BinaryStream chunks(customData);
		baseLib::ChunkReader reader(chunks);
		reader.add("MIDI", 1, [&](baseLib::BinaryStream& _stream, uint32_t)
		{
			_stream.read(midi);
			found = true;
		});
		require(reader.tryRead() && found, "the project has no device state");

		baseLib::BinaryStream rebuilt;
		{
			baseLib::ChunkWriter writer(rebuilt, "MIDI", 1);
			rebuilt.write(midi);
		}
		std::vector<uint8_t> rebuiltData;
		rebuilt.toVector(rebuiltData);

		baseLib::BinaryStream result;
		result.write(magic);
		result.write(version);
		result.write(rebuiltData);
		std::vector<uint8_t> bytes;
		result.toVector(bytes);
		return bytes;
	}

	class Instance
	{
	public:
		Instance(const md::MachineModel _model, const juce::File& _firmware, const juce::File& _rescue)
			: processor(_model, config(_firmware, _rescue), false), audioProcessor(processor), audio(2, g_blockSize)
		{
			audioProcessor.prepareToPlay(48000.0, g_blockSize);
		}

		~Instance()
		{
			audioProcessor.releaseResources();
		}

		void process(const uint32_t _blocks)
		{
			for(uint32_t block = 0; block < _blocks; ++block)
			{
				audio.clear();
				midi.clear();
				audioProcessor.processBlock(audio, midi);
				// What the processor's timer does in the plug-in.
				if((block & 15u) == 0)
				{
					(void)processor.serviceProjectStateRestore();
					(void)processor.serviceFactoryInitialization();
				}
			}
		}

		template<typename F> auto withDevice(F&& _f)
		{
			return processor.getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				require(device != nullptr, "the processor has no local device");
				return _f(*device);
			});
		}

		// Until the firmware runs and no restore or first-run flash setup (Machinedrum) is pending.
		void boot()
		{
			for(uint32_t block = 0; block < 60000; ++block)
			{
				process(16);
				const bool ready = withDevice([](md::Device& _device)
				{
					auto& hardware = _device.getHardware();
					return !_device.isProjectStateRestorePending() && hardware.isAudioReady()
						&& hardware.isFirmwareMidiReady() && !hardware.isFactoryFlashInitializationExpected();
				});
				if(ready)
				{
					process(400);	// let the firmware settle
					return;
				}
			}
			throw std::runtime_error("the machine did not boot");
		}

		RestoreStatus restore()
		{
			for(uint32_t block = 0; block < 60000; ++block)
			{
				process(16);
				const auto status = withDevice([](md::Device& _device) { return _device.projectStateRestoreStatus(); });
				if(status == RestoreStatus::Idle || status == RestoreStatus::Failed)
					return status;
			}
			throw std::runtime_error("the project restore did not finish");
		}

		uint64_t fingerprint()
		{
			return withDevice([](md::Device& _device) { return _device.getHardware().firmwareFingerprint(); });
		}

		std::vector<uint8_t> patchRam()
		{
			return withDevice([](md::Device& _device) { return _device.getHardware().copyPatchRam(); });
		}

		std::vector<uint8_t> save()
		{
			juce::MemoryBlock block;
			audioProcessor.getStateInformation(block);
			const auto* bytes = static_cast<const uint8_t*>(block.getData());
			return {bytes, bytes + block.getSize()};
		}

		void load(const std::vector<uint8_t>& _project)
		{
			audioProcessor.setStateInformation(_project.data(), static_cast<int>(_project.size()));
		}

		mdJucePlugin::AudioPluginAudioProcessor processor;
		juce::AudioProcessor& audioProcessor;

	private:
		static mdJucePlugin::AudioPluginAudioProcessor::EphemeralConfig config(const juce::File& _firmware,
			const juce::File& _rescue)
		{
			mdJucePlugin::AudioPluginAudioProcessor::EphemeralConfig result;
			// A home of its own, where the Machinedrum keeps the flash of its first run, as in the plug-in.
			result.deviceHomePath = _firmware.getParentDirectory().getChildFile("home").getFullPathName().toStdString() + "/";
			result.firmwareFolder = _firmware.getFullPathName().toStdString();
			result.rescueFolder = _rescue.getFullPathName().toStdString();
			return result;
		}

		static constexpr int g_blockSize = 256;
		juce::AudioBuffer<float> audio;
		juce::MidiBuffer midi;
	};

	void testGitHub(const juce::File& _root, const std::vector<uint8_t>& _mdRom, const std::vector<uint8_t>& _mmRom)
	{
		for(const auto model : {md::MachineModel::Monomachine, md::MachineModel::Machinedrum})
		{
			std::vector<mdJucePlugin::customFirmware::Release> releases;
			std::string error;
			require(mdJucePlugin::customFirmware::fetchReleases(model, releases, error), error);
			require(!releases.empty(), "no release with a package");
			const auto& newest = releases.front();
			std::vector<uint8_t> zip;
			require(mdJucePlugin::customFirmware::download(newest.assetUrl, zip, error), error);
			require(static_cast<int64_t>(zip.size()) == newest.assetSize, "the download is incomplete");
			const mdJucePlugin::customFirmware::Store store(_root.getChildFile(model == md::MachineModel::Monomachine
				? "mm" : "md"), model);
			std::string name;
			require(store.install(zip, model == md::MachineModel::Monomachine ? _mmRom : _mdRom, name, error), error);
			require(store.list().size() == 1 && store.list().front().name == name, "the package is not listed");
			std::printf("%s: %zu releases, newest %s%s installs as %s\n",
				model == md::MachineModel::Monomachine ? "Monomachine" : "Machinedrum", releases.size(),
				newest.tag.c_str(), newest.prerelease ? " (beta)" : "", name.c_str());
		}
	}

	void testPackage(const juce::File& _package, const juce::File& _root)
	{
		const auto zip = readFile(_package);
		const auto model = packageModel(zip);
		const auto firmware = _root.getChildFile("firmware");
		const auto rescue = _root.getChildFile("rescue");
		require(_root.getChildFile("home").getChildFile("nvram").createDirectory(), "could not create the home folder");
		std::printf("%s (%s)\n", _package.getFileName().toRawUTF8(),
			model == md::MachineModel::Monomachine ? "Monomachine" : "Machinedrum");

		Instance a(model, firmware, rescue);
		a.boot();
		const auto officialFingerprint = a.fingerprint();
		require(officialFingerprint == md::RomLoader::officialFingerprint(model), "the official OS does not run first");

		std::string name, error;
		require(a.processor.getFirmwareStore().install(zip, a.processor.getOfficialFirmwareImage(), name, error), error);
		a.processor.refreshInstalledFirmware();
		require(a.processor.getFirmwareIds().size() == 2 && a.processor.getFirmwareIds()[1] == name
			&& a.processor.getFirmwareNames().size() == 2, "the installed package is not listed");
		const auto image = a.processor.getFirmwareStore().image(name, a.processor.getOfficialFirmwareImage(), error);
		require(image != nullptr, error);
		const auto customFingerprint = md::RomLoader::fingerprint(*image);
		std::printf("  installed %s\n", name.c_str());

		const auto officialProject = a.save();
		const auto memory = a.patchRam();
		std::string result;
		require(a.processor.switchFirmware(1, nullptr, result), result);
		require(a.processor.getFirmwareIndex() == 1 && a.fingerprint() == customFingerprint,
			"the machine does not run the custom firmware after the switch");
		require(a.patchRam() == memory, "the switch did not carry the machine's memory");
		require(rescue.findChildFiles(juce::File::findFiles, false, "*before firmware switch*.state").size() == 1,
			"the switch did not back the project up");
		a.boot();
		const auto customProject = a.save();
		std::printf("  switches to it, keeps the memory and backs the project up\n");

		// A project of custom firmware reloads on it.
		Instance b(model, firmware, _root.getChildFile("rescue-b"));
		b.boot();
		b.load(customProject);
		require(b.processor.getFirmwareIndex() == 1, "the project did not select its firmware");
		require(b.restore() == RestoreStatus::Idle, "the project did not restore on its firmware");
		require(b.fingerprint() == customFingerprint, "the project runs on other firmware");
		std::printf("  a project saved on it reloads on it\n");

		// Where the firmware is not installed, the project is refused and kept, not loaded into the official OS.
		const auto rescueC = _root.getChildFile("rescue-c");
		Instance c(model, _root.getChildFile("firmware-none"), rescueC);
		c.boot();
		c.load(customProject);
		require(c.processor.getFirmwareIndex() == 0 && c.fingerprint() == officialFingerprint,
			"the machine left the official OS for firmware that is not there");
		require(c.processor.getMissingFirmware() == name, "the missing firmware is not named");
		require(c.restore() == RestoreStatus::Failed, "the project restored into the official OS");
		(void)c.processor.serviceProjectStateRestore();
		const auto rescued = c.processor.getRescuedProjectPath();
		require(!rescued.empty() && readFile(juce::File(rescued)) == customProject,
			"the refused project was not kept byte for byte");
		std::printf("  without it installed, the project is refused and kept\n");

		// A project of the official OS switches the machine back, an old one without a firmware choice too.
		b.load(officialProject);
		require(b.processor.getFirmwareIndex() == 0 && b.restore() == RestoreStatus::Idle
			&& b.fingerprint() == officialFingerprint, "an official project did not switch back to the official OS");
		require(b.processor.switchFirmware(1, nullptr, result), result);
		b.boot();
		b.load(withoutFirmwareChunk(officialProject));
		require(b.processor.getFirmwareIndex() == 0 && b.restore() == RestoreStatus::Idle
			&& b.fingerprint() == officialFingerprint, "an old project did not run on the official OS");
		std::printf("  official projects, old ones too, switch back to the official OS\n");

		// And the switch back.
		const auto customMemory = a.patchRam();
		require(a.processor.switchFirmware(0, nullptr, result), result);
		require(a.processor.getFirmwareIndex() == 0 && a.fingerprint() == officialFingerprint,
			"the machine does not run the official OS after switching back");
		require(a.patchRam() == customMemory, "switching back did not carry the machine's memory");
		a.boot();
		std::printf("  switches back to the official OS\n");
	}
}

int main(const int _argc, char** _argv)
{
	const auto* mdPath = std::getenv("GEARMULATOR_MD_FIRMWARE_BIN");
	const auto* mmPath = std::getenv("GEARMULATOR_MM_FIRMWARE_BIN");
	if(_argc < 2 || !mdPath || !*mdPath || !mmPath || !*mmPath)
	{
		std::puts("mdCustomFirmwareTest: SKIP (firmware images or packages not supplied)");
		return 77;
	}

	juce::ScopedJuceInitialiser_GUI juce;
	const auto root = juce::File::getSpecialLocation(juce::File::tempDirectory)
		.getNonexistentChildFile("mdCustomFirmwareTest", "", false);
	try
	{
		synthLib::RomLoader::addSearchPath(juce::File(mdPath).getParentDirectory().getFullPathName().toStdString() + "/");
		synthLib::RomLoader::addSearchPath(juce::File(mmPath).getParentDirectory().getFullPathName().toStdString() + "/");
		if(std::string(_argv[1]) == "--github")
		{
			testGitHub(root, readFile(juce::File(mdPath)), readFile(juce::File(mmPath)));
			root.deleteRecursively();
			std::puts("mdCustomFirmwareTest: PASS");
			return 0;
		}
		for(int i = 1; i < _argc; ++i)
		{
			const auto folder = root.getChildFile(juce::String(i));
			require(folder.createDirectory(), "could not create " + folder.getFullPathName().toStdString());
			testPackage(juce::File::getCurrentWorkingDirectory().getChildFile(juce::String::fromUTF8(_argv[i])), folder);
		}
		root.deleteRecursively();
		std::puts("mdCustomFirmwareTest: PASS");
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::fprintf(stderr, "mdCustomFirmwareTest: %s\n", _e.what());
		std::fprintf(stderr, "mdCustomFirmwareTest: files kept in %s\n", root.getFullPathName().toRawUTF8());
		return 1;
	}
}
