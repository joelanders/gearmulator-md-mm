// Manual acceptance test for custom firmware recipes (mdcfw.h) with real firmware: builds each recipe
// from the official image, boots the result through md::Device, the plug-in's path, and checks that
// project state stays with its firmware and that a firmware switch keeps the machine's memory.
//
//   GEARMULATOR_MD_FIRMWARE_BIN=<MD 1.63 image> GEARMULATOR_MM_FIRMWARE_BIN=<MM 1.32b image>
//   cfwFirmwareTest <recipe.json>...
//
// No firmware or recipe is bundled; without them the test is skipped.

#include "mdLib/mdcfw.h"
#include "mdLib/mddevice.h"
#include "mdLib/mdromloader.h"
#include "mdLib/mdsysexautomation.h"
#include "baseLib/filesystem.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

namespace
{
	namespace sysex = md::automation::sysex;

	void require(const bool _condition, const std::string& _message)
	{
		if(!_condition)
			throw std::runtime_error(_message);
	}

	// Machine seconds until the DSPs and the firmware's MIDI are up
	double boot(md::Hardware& _hardware)
	{
		constexpr uint32_t step = md::g_samplerate / 10;
		for(uint32_t frames = 0; frames < md::g_samplerate * 40; frames += step)
		{
			for(uint32_t done = 0; done < step; done += 256)
				_hardware.advance(256);
			if(_hardware.isAudioReady() && _hardware.isFirmwareMidiReady())
			{
				// let the firmware settle its first screen
				for(uint32_t done = 0; done < md::g_samplerate; done += 256)
					_hardware.advance(256);
				return static_cast<double>(frames + step) / md::g_samplerate;
			}
		}
		throw std::runtime_error("the firmware did not finish booting within 40 s of machine time");
	}

	uint8_t currentKit(md::Hardware& _hardware, const md::MachineModel _model)
	{
		std::vector<synthLib::SMidiEvent> events;
		_hardware.readMidiOut(events);
		const auto request = sysex::statusRequest(_model, sysex::StatusParameter::Kit);
		synthLib::SMidiEvent event(synthLib::MidiEventSource::Host);
		event.sysex.assign(request.begin(), request.end());
		require(_hardware.sendMidi(event), "SysEx rejected");
		for(int attempt = 0; attempt < 40; ++attempt)
		{
			for(uint32_t done = 0; done < md::g_samplerate / 10; done += 256)
				_hardware.advance(256);
			events.clear();
			_hardware.readMidiOut(events);
			for(const auto& e : events)
			{
				const auto response = sysex::parseStatusResponse(_model, e.sysex);
				if(response && response->parameter == sysex::StatusParameter::Kit)
					return response->value;
			}
		}
		throw std::runtime_error("the firmware did not answer a status request");
	}

	std::unique_ptr<md::Device> makeDevice(const std::vector<uint8_t>& _rom, const md::MachineModel _model)
	{
		synthLib::DeviceCreateParams params;
		params.romData = _rom;
		params.romName = "test";
		params.customData = md::deviceCustomData(_model);
		// Empty homePath: no NVRAM or caches from disk.
		auto device = std::make_unique<md::Device>(params);
		require(device->isValid(), "the device did not accept the image");
		require(device->getHardware().firmwareFingerprint() == md::RomLoader::fingerprint(_rom),
			"the device runs another image than the one it was given");
		return device;
	}

	void testRecipe(const std::string& _path, const std::vector<uint8_t>& _mdRom, const std::vector<uint8_t>& _mmRom)
	{
		std::vector<uint8_t> json;
		require(baseLib::filesystem::readFile(json, _path), "could not read " + _path);
		const std::string recipe(json.begin(), json.end());
		md::cfw::RecipeInfo info;
		std::string error;
		require(md::cfw::readRecipeInfo(info, recipe, error), error);
		const auto model = info.model;
		const auto& stock = model == md::MachineModel::Monomachine ? _mmRom : _mdRom;
		std::printf("%s (schema %u)\n", info.name.c_str(), info.schemaVersion);

		const auto t0 = std::chrono::steady_clock::now();
		std::vector<uint8_t> image;
		require(md::cfw::applyRecipe(image, stock, recipe, error), error);
		std::printf("  built in %.2f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
		require(md::RomLoader::isCustomFirmwareImage(image, model) && !md::RomLoader::isRomForModel(image, model),
			"the image is not recognised as a custom firmware image");

		// Boot, answer SysEx, save and restore.
		auto cfw = makeDevice(image, model);
		std::printf("  booted in %.1f s machine time\n", boot(cfw->getHardware()));
		const auto kit = currentKit(cfw->getHardware(), model);
		std::vector<uint8_t> state;
		require(cfw->getState(state, synthLib::StateTypeGlobal), "state capture failed");
		auto restored = makeDevice(image, model);
		require(restored->setState(state, synthLib::StateTypeGlobal), "state did not restore into the same firmware");
		boot(restored->getHardware());
		require(currentKit(restored->getHardware(), model) == kit, "restored machine is on another kit");
		std::printf("  state restores into the same firmware\n");

		// Project state does not cross firmwares, in either direction.
		auto official = makeDevice(stock, model);
		require(!official->setState(state, synthLib::StateTypeGlobal), "custom firmware state restored into the official OS");
		std::vector<uint8_t> officialState;
		require(official->getState(officialState, synthLib::StateTypeGlobal), "official state capture failed");
		require(!restored->setState(officialState, synthLib::StateTypeGlobal), "official state restored into custom firmware");
		std::printf("  state refuses the other firmware\n");

		// A firmware switch carries the machine over.
		boot(official->getHardware());
		const auto patchRam = official->getHardware().copyPatchRam();
		std::vector<uint8_t> migration;
		require(official->encodeFirmwareMigrationState(migration, image, error), error);
		auto switched = makeDevice(image, model);
		require(switched->setState(migration, synthLib::StateTypeGlobal), "migration state did not restore");
		require(switched->getHardware().copyPatchRam() == patchRam, "migration did not carry the patch RAM");
		std::printf("  booted after the switch in %.1f s machine time\n", boot(switched->getHardware()));
		currentKit(switched->getHardware(), model);

		std::vector<uint8_t> back;
		require(switched->encodeFirmwareMigrationState(back, stock, error), error);
		auto again = makeDevice(stock, model);
		require(again->setState(back, synthLib::StateTypeGlobal), "migration back to the official OS did not restore");
		boot(again->getHardware());
		currentKit(again->getHardware(), model);
		std::printf("  switches to the custom firmware and back\n");
	}
}

int main(const int _argc, char** _argv)
{
	const auto* mdPath = std::getenv("GEARMULATOR_MD_FIRMWARE_BIN");
	const auto* mmPath = std::getenv("GEARMULATOR_MM_FIRMWARE_BIN");
	if(_argc < 2 || !mdPath || !mmPath)
	{
		std::puts("cfwFirmwareTest: SKIP (firmware images or recipes not supplied)");
		return 77;
	}
	try
	{
		std::vector<uint8_t> mdRom, mmRom;
		require(baseLib::filesystem::readFile(mdRom, mdPath) && md::RomLoader::isRomForModel(mdRom, md::MachineModel::Machinedrum),
			"GEARMULATOR_MD_FIRMWARE_BIN is not the Machinedrum OS 1.63 image");
		require(baseLib::filesystem::readFile(mmRom, mmPath) && md::RomLoader::isRomForModel(mmRom, md::MachineModel::Monomachine),
			"GEARMULATOR_MM_FIRMWARE_BIN is not the Monomachine OS 1.32b image");
		for(int i = 1; i < _argc; ++i)
			testRecipe(_argv[i], mdRom, mmRom);
		std::puts("cfwFirmwareTest: PASS");
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::fprintf(stderr, "cfwFirmwareTest: %s\n", _e.what());
		return 1;
	}
}
