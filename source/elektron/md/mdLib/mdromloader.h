#pragma once

#include "mdrom.h"

#include "synthLib/romLoader.h"

namespace md
{
	class RomLoader : synthLib::RomLoader
	{
	public:
		static Rom findROM();
		static Rom findROM(MachineModel _model);
		static bool isSupportedImage(size_t _size, uint64_t _fingerprint,
			MachineModel _model);
		// The official image of the model, which findROM() looks for
		static bool isRomForModel(const std::vector<uint8_t>& _data, MachineModel _model);
		// An image built from the official one by a custom firmware recipe: the official boot loader
		// and everything above the OS region unchanged, another OS update image in between.
		// findROM() never returns one; the plug-in passes it in DeviceCreateParams::romData.
		static bool isCustomFirmwareImage(const std::vector<uint8_t>& _data, MachineModel _model);
		// Either of the above
		static bool isAcceptedImage(const std::vector<uint8_t>& _data, MachineModel _model);

		static uint64_t fingerprint(const uint8_t* _data, size_t _size);
		static uint64_t fingerprint(const std::vector<uint8_t>& _data);
		static uint64_t officialFingerprint(MachineModel _model);
	};
}
