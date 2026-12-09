#include "mdromloader.h"

#include "mdcfw.h"

namespace md
{
	Rom RomLoader::findROM()
	{
		return findROM(MachineModel::Machinedrum);
	}

	Rom RomLoader::findROM(const MachineModel _model)
	{
		const auto files = findFiles(".bin", g_romSize, g_romSize);

		if(files.empty())
			return {};

		for (const auto& file : files)
		{
			auto rom = Rom(file);
			if(rom.isValid() && isRomForModel(rom.data(), _model))
				return rom;
		}
		return {};
	}

	bool RomLoader::isSupportedImage(const size_t _size,
		const uint64_t _fingerprint, const MachineModel _model)
	{
		if(_size != g_romSize)
			return false;
		return _model == MachineModel::Monomachine
			? _fingerprint == g_mmOs132bFingerprint
			: _fingerprint == g_mdOs163Fingerprint;
	}

	bool RomLoader::isRomForModel(const std::vector<uint8_t>& _data,
		const MachineModel _model)
	{
		if(_data.size() != g_romSize)
			return false;

		// Accept only a supported image for the requested product.
		return isSupportedImage(_data.size(), fingerprint(_data), _model);
	}

	bool RomLoader::isCustomFirmwareImage(const std::vector<uint8_t>& _data,
		const MachineModel _model)
	{
		if(_data.size() != g_romSize)
			return false;
		const bool mm = _model == MachineModel::Monomachine;
		if(fingerprint(_data.data(), cfw::g_osImageRomOffset)
			!= (mm ? g_mmBootLoaderFingerprint : g_mdBootLoaderFingerprint))
			return false;
		if(fingerprint(_data.data() + cfw::g_osImageRomEnd, _data.size() - cfw::g_osImageRomEnd)
			!= (mm ? g_mmAboveOsFingerprint : g_mdAboveOsFingerprint))
			return false;
		return !isRomForModel(_data, _model);
	}

	bool RomLoader::isAcceptedImage(const std::vector<uint8_t>& _data,
		const MachineModel _model)
	{
		return isRomForModel(_data, _model) || isCustomFirmwareImage(_data, _model);
	}

	uint64_t RomLoader::fingerprint(const uint8_t* const _data, const size_t _size)
	{
		uint64_t result = 14695981039346656037ull;
		for(size_t i = 0; i < _size; ++i)
		{
			result ^= _data[i];
			result *= 1099511628211ull;
		}
		return result;
	}

	uint64_t RomLoader::fingerprint(const std::vector<uint8_t>& _data)
	{
		return fingerprint(_data.data(), _data.size());
	}

	uint64_t RomLoader::officialFingerprint(const MachineModel _model)
	{
		return _model == MachineModel::Monomachine ? g_mmOs132bFingerprint : g_mdOs163Fingerprint;
	}
}
