#include "mdstate.h"

#include "mdplusdrive.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>

namespace md
{
	namespace
	{
		constexpr std::array<uint8_t, 4> g_magic = {'M', 'D', 'S', 'T'};
		constexpr uint16_t g_version1 = 1;
		constexpr uint16_t g_version1HeaderSize = 20;
		constexpr uint16_t g_version2 = 2;
		constexpr uint16_t g_version2HeaderSize = 28;
		// Version 6 is Monomachine version 2 plus the FNV-1a fingerprint of the firmware image
		// that wrote it, used when that is not the official OS 1.32b. Such a state restores only
		// into the same image; version 2 restores into the official image only.
		constexpr uint16_t g_version6 = 6;
		constexpr uint16_t g_version6HeaderSize = 36;
		constexpr uint16_t g_version3 = 3;
		constexpr uint16_t g_version4 = 4;
		constexpr uint16_t g_version3HeaderSize = 52;
		constexpr uint16_t g_version3FlashFlag = 1;
		// Version 5 is version 4 plus a project-owned sparse +Drive image appended
		// after the flash entries. Its size and CRC extend the header to 60 bytes.
		constexpr uint16_t g_version5 = 5;
		constexpr uint16_t g_plusDriveHeaderSize = 60;
		constexpr uint16_t g_plusDriveFlag = 2;
		constexpr uint16_t g_plusDriveFlags = g_version3FlashFlag | g_plusDriveFlag;
		constexpr uint32_t g_plusDriveMinimumSize = 16;
		constexpr uint32_t g_sectorEntryHeaderSize = 8;
		constexpr std::array<uint8_t, 4> g_cacheMagic = {'M', 'D', 'F', 'C'};
		constexpr uint16_t g_cacheVersion = 2;
		constexpr uint16_t g_cacheHeaderSize = 36;

		void appendU16(std::vector<uint8_t>& _dst, const uint16_t _value)
		{
			_dst.push_back(static_cast<uint8_t>(_value >> 8));
			_dst.push_back(static_cast<uint8_t>(_value));
		}

		void appendU32(std::vector<uint8_t>& _dst, const uint32_t _value)
		{
			_dst.push_back(static_cast<uint8_t>(_value >> 24));
			_dst.push_back(static_cast<uint8_t>(_value >> 16));
			_dst.push_back(static_cast<uint8_t>(_value >> 8));
			_dst.push_back(static_cast<uint8_t>(_value));
		}

		void appendU64(std::vector<uint8_t>& _dst, const uint64_t _value)
		{
			appendU32(_dst, static_cast<uint32_t>(_value >> 32));
			appendU32(_dst, static_cast<uint32_t>(_value));
		}

		uint16_t readU16(const std::vector<uint8_t>& _src, const size_t _offset)
		{
			return static_cast<uint16_t>(
				(static_cast<uint16_t>(_src[_offset]) << 8) |
				static_cast<uint16_t>(_src[_offset + 1]));
		}

		uint32_t readU32(const std::vector<uint8_t>& _src, const size_t _offset)
		{
			return
				(static_cast<uint32_t>(_src[_offset]) << 24) |
				(static_cast<uint32_t>(_src[_offset + 1]) << 16) |
				(static_cast<uint32_t>(_src[_offset + 2]) << 8) |
				static_cast<uint32_t>(_src[_offset + 3]);
		}

		uint64_t readU64(const std::vector<uint8_t>& _src, const size_t _offset)
		{
			return (static_cast<uint64_t>(readU32(_src, _offset)) << 32)
				| readU32(_src, _offset + 4);
		}

		// Table-driven reflected CRC-32 (polynomial 0xedb88320). Project states that
		// carry a +Drive can be hundreds of MiB, and getState runs under the device
		// lock, so the bitwise loop was the dominant save cost.
		constexpr std::array<uint32_t, 256> makeCrc32Table()
		{
			std::array<uint32_t, 256> table{};
			for(uint32_t i = 0; i < 256; ++i)
			{
				uint32_t crc = i;
				for(uint32_t bit = 0; bit < 8; ++bit)
					crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
				table[i] = crc;
			}
			return table;
		}
		constexpr auto g_crc32Table = makeCrc32Table();

		uint32_t updateCrc32(uint32_t _crc, const uint8_t* const _data,
			const size_t _size)
		{
			for(size_t i = 0; i < _size; ++i)
				_crc = g_crc32Table[(_crc ^ _data[i]) & 0xffu] ^ (_crc >> 8);
			return _crc;
		}

		uint32_t crc32(const uint8_t* const _data, const size_t _size)
		{
			return ~updateCrc32(0xffffffffu, _data, _size);
		}

		uint32_t flashStateCrc(const std::vector<uint8_t>& _state,
			const size_t _headerOffset, const size_t _overlayOffset,
			const size_t _overlaySize)
		{
			// Bind the baseline fingerprint and flash geometry to the sector data.
			// The patch RAM has its own CRC, and bytes before offset 20 are all
			// independently validated during decode.
			auto crc = updateCrc32(0xffffffffu, _state.data() + _headerOffset + 20,
				28);
			crc = updateCrc32(crc, _state.data() + _overlayOffset, _overlaySize);
			return ~crc;
		}

		void writeU32(std::vector<uint8_t>& _dst, const size_t _offset,
			const uint32_t _value)
		{
			_dst[_offset] = static_cast<uint8_t>(_value >> 24);
			_dst[_offset + 1] = static_cast<uint8_t>(_value >> 16);
			_dst[_offset + 2] = static_cast<uint8_t>(_value >> 8);
			_dst[_offset + 3] = static_cast<uint8_t>(_value);
		}

		bool validPlusDrivePayload(const uint8_t* const _data, const size_t _size)
		{
			return _size >= g_plusDriveMinimumSize
				&& _size <= g_plusDriveMaxSerializedBytes
				&& PlusDrive::validateStorage(_data, _size);
		}

		uint8_t modelTag(const MachineModel _model)
		{
			return _model == MachineModel::Monomachine ? 1 : 0;
		}

		uint64_t fingerprint(const std::vector<uint8_t>& _data)
		{
			uint64_t result = 14695981039346656037ull;
			for(const auto byte : _data)
			{
				result ^= byte;
				result *= 1099511628211ull;
			}
			return result;
		}

		bool validStateType(const synthLib::StateType _type)
		{
			return _type == synthLib::StateTypeGlobal ||
				_type == synthLib::StateTypeCurrentProgram;
		}

		bool hasMagic(const std::vector<uint8_t>& _state)
		{
			return _state.size() >= g_magic.size()
				&& std::equal(g_magic.begin(), g_magic.end(), _state.begin());
		}

		bool decodeVersion1(std::vector<uint8_t>& _patchRam,
			const std::vector<uint8_t>& _state, const MachineModel _expectedModel,
			const synthLib::StateType _expectedType)
		{
			if(_state.size() < g_version1HeaderSize || !hasMagic(_state)
				|| readU16(_state, 4) != g_version1
				|| readU16(_state, 6) != g_version1HeaderSize)
				return false;
			if(_state[8] != modelTag(_expectedModel)
				|| _state[9] != static_cast<uint8_t>(_expectedType)
				|| readU16(_state, 10) != 0)
				return false;

			const auto payloadSize = readU32(_state, 12);
			if(payloadSize != g_patchRamStateSize
				|| _state.size() != static_cast<size_t>(g_version1HeaderSize) + payloadSize)
				return false;
			const auto* const payload = _state.data() + g_version1HeaderSize;
			if(readU32(_state, 16) != crc32(payload, payloadSize))
				return false;

			std::vector<uint8_t> decoded(payload, payload + payloadSize);
			_patchRam.swap(decoded);
			return true;
		}

		bool decodeVersion2(DecodedState& _decoded,
			const std::vector<uint8_t>& _state,
			const std::vector<uint8_t>& _romBaseline,
			const MachineModel _expectedModel,
			const synthLib::StateType _expectedType)
		{
			if(_state.size() < 8)
				return false;
			const auto version = readU16(_state, 4);
			const auto headerSize = version == g_version6 ? g_version6HeaderSize : g_version2HeaderSize;
			if(_expectedModel != MachineModel::Monomachine
				|| (version != g_version2 && version != g_version6)
				|| _state.size() < headerSize || !hasMagic(_state)
				|| readU16(_state, 6) != headerSize
				|| _state[8] != modelTag(_expectedModel)
				|| _state[9] != static_cast<uint8_t>(_expectedType)
				|| readU16(_state, 10) != 0)
				return false;
			// Kits, patterns and songs belong to the firmware that wrote them. Without a firmware
			// image to compare with (tests, tools), version 2 is read as before.
			if(version == g_version6)
			{
				if(_romBaseline.empty() || readU64(_state, 28) != fingerprint(_romBaseline))
					return false;
			}
			else if(!_romBaseline.empty() && fingerprint(_romBaseline) != g_mmOs132bFingerprint)
			{
				return false;
			}
			const auto patchSize = readU32(_state, 12);
			const auto userFlashSize = readU32(_state, 20);
			if(patchSize != g_patchRamStateSize
				|| userFlashSize != g_mmUserFlashStateSize
				|| _state.size() != static_cast<size_t>(headerSize)
					+ patchSize + userFlashSize)
				return false;
			const auto* const patch = _state.data() + headerSize;
			const auto* const userFlash = patch + patchSize;
			if(readU32(_state, 16) != crc32(patch, patchSize)
				|| readU32(_state, 24) != crc32(userFlash, userFlashSize))
				return false;

			DecodedState decoded;
			decoded.patchRam.assign(patch, patch + patchSize);
			decoded.userFlash.assign(userFlash, userFlash + userFlashSize);
			decoded.containsFlash = true;
			_decoded = std::move(decoded);
			return true;
		}

		bool makeFlashOverlay(FlashSectorOverlay& _overlay,
			const std::vector<uint8_t>& _flashData,
			const std::vector<uint8_t>& _baseline,
			const std::vector<uint8_t>& _romBaseline,
			const bool _includeUnchanged = false)
		{
			if(_flashData.size() != g_romSize || _baseline.size() != g_romSize
				|| _romBaseline.size() != g_romSize)
				return false;

			FlashSectorOverlay overlay;
			overlay.romFingerprint = fingerprint(_romBaseline);
			overlay.baselineFingerprint = fingerprint(_baseline);
			overlay.flashSize = static_cast<uint32_t>(_flashData.size());
			for(size_t sector = 0; sector < _flashData.size() / g_uwFlashSectorSize;
				++sector)
			{
				const auto offset = sector * g_uwFlashSectorSize;
				if(!_includeUnchanged && std::equal(_flashData.begin() + offset,
					_flashData.begin() + offset + g_uwFlashSectorSize,
					_baseline.begin() + offset))
					continue;
				overlay.sectors.push_back(static_cast<uint16_t>(sector));
				overlay.data.insert(overlay.data.end(), _flashData.begin() + offset,
					_flashData.begin() + offset + g_uwFlashSectorSize);
			}
			overlay.valid = true;
			_overlay = std::move(overlay);
			return true;
		}

		bool validFlashOverlay(const FlashSectorOverlay& _overlay,
			const std::vector<uint8_t>& _romBaseline)
		{
			if(!_overlay.valid || _romBaseline.size() != g_romSize
				|| _overlay.romFingerprint != fingerprint(_romBaseline)
				|| _overlay.flashSize != g_romSize
				|| _overlay.sectors.size() > g_romSize / g_uwFlashSectorSize
				|| _overlay.data.size()
					!= _overlay.sectors.size() * static_cast<size_t>(g_uwFlashSectorSize))
				return false;
			for(size_t i = 0; i < _overlay.sectors.size(); ++i)
				if(_overlay.sectors[i] >= g_romSize / g_uwFlashSectorSize
					|| (i && _overlay.sectors[i] <= _overlay.sectors[i - 1]))
					return false;
			return true;
		}

		void appendFlashEntries(std::vector<uint8_t>& _dst,
			const FlashSectorOverlay& _overlay)
		{
			for(size_t i = 0; i < _overlay.sectors.size(); ++i)
			{
				const auto dataOffset = i * static_cast<size_t>(g_uwFlashSectorSize);
				appendU16(_dst, _overlay.sectors[i]);
				appendU16(_dst, 0);
				appendU32(_dst, crc32(_overlay.data.data() + dataOffset,
					g_uwFlashSectorSize));
				_dst.insert(_dst.end(), _overlay.data.begin() + dataOffset,
					_overlay.data.begin() + dataOffset + g_uwFlashSectorSize);
			}
		}

		bool decodeFlashEntries(FlashSectorOverlay& _overlay,
			const std::vector<uint8_t>& _src, size_t _offset,
			const uint16_t _sectorCount)
		{
			FlashSectorOverlay overlay = _overlay;
			overlay.sectors.reserve(_sectorCount);
			overlay.data.reserve(static_cast<size_t>(_sectorCount) * g_uwFlashSectorSize);
			for(uint16_t entry = 0; entry < _sectorCount; ++entry)
			{
				const auto sector = readU16(_src, _offset);
				if(readU16(_src, _offset + 2) != 0
					|| sector >= g_romSize / g_uwFlashSectorSize
					|| (entry && sector <= overlay.sectors.back()))
					return false;
				const auto* const data = _src.data() + _offset + g_sectorEntryHeaderSize;
				if(readU32(_src, _offset + 4) != crc32(data, g_uwFlashSectorSize))
					return false;
				overlay.sectors.push_back(sector);
				overlay.data.insert(overlay.data.end(), data, data + g_uwFlashSectorSize);
				_offset += g_sectorEntryHeaderSize + g_uwFlashSectorSize;
			}
			overlay.valid = true;
			_overlay = std::move(overlay);
			return true;
		}
	}

	bool encodeState(std::vector<uint8_t>& _state, const std::vector<uint8_t>& _patchRam,
		const MachineModel _model, const synthLib::StateType _type)
	{
		return encodeState(_state, _patchRam, _model, _type, {});
	}

	bool encodeState(std::vector<uint8_t>& _state,
		const std::vector<uint8_t>& _patchRam, const MachineModel _model,
		const synthLib::StateType _type,
		const std::vector<uint8_t>& _userFlash)
	{
		return encodeState(_state, _patchRam, _model, _type, _userFlash, g_mmOs132bFingerprint);
	}

	bool encodeState(std::vector<uint8_t>& _state,
		const std::vector<uint8_t>& _patchRam, const MachineModel _model,
		const synthLib::StateType _type,
		const std::vector<uint8_t>& _userFlash, const uint64_t _romFingerprint)
	{
		if(_patchRam.size() != g_patchRamStateSize || !validStateType(_type))
			return false;
		const bool containsUserFlash = !_userFlash.empty();
		if(containsUserFlash && (_model != MachineModel::Monomachine
			|| _userFlash.size() != g_mmUserFlashStateSize))
			return false;
		const bool customFirmware = containsUserFlash && _romFingerprint != g_mmOs132bFingerprint;

		const auto originalSize = _state.size();
		const auto headerSize = customFirmware ? g_version6HeaderSize
			: containsUserFlash ? g_version2HeaderSize : g_version1HeaderSize;
		_state.reserve(originalSize + headerSize + _patchRam.size()
			+ _userFlash.size());
		_state.insert(_state.end(), g_magic.begin(), g_magic.end());
		appendU16(_state, customFirmware ? g_version6 : containsUserFlash ? g_version2 : g_version1);
		appendU16(_state, headerSize);
		_state.push_back(modelTag(_model));
		_state.push_back(static_cast<uint8_t>(_type));
		appendU16(_state, 0);
		appendU32(_state, static_cast<uint32_t>(_patchRam.size()));
		appendU32(_state, crc32(_patchRam.data(), _patchRam.size()));
		if(containsUserFlash)
		{
			appendU32(_state, static_cast<uint32_t>(_userFlash.size()));
			appendU32(_state, crc32(_userFlash.data(), _userFlash.size()));
		}
		if(customFirmware)
			appendU64(_state, _romFingerprint);
		_state.insert(_state.end(), _patchRam.begin(), _patchRam.end());
		_state.insert(_state.end(), _userFlash.begin(), _userFlash.end());
		return true;
	}

	bool encodeState(std::vector<uint8_t>& _state,
		const std::vector<uint8_t>& _patchRam,
		const std::vector<uint8_t>& _flashData,
		const std::vector<uint8_t>& _factoryFlashBaseline,
		const std::vector<uint8_t>& _romBaseline,
		const MachineModel _model, const synthLib::StateType _type,
		const std::vector<uint8_t>& _plusDrive)
	{
		FlashSectorOverlay overlay;
		// A ROM-relative fallback must describe every sector, including a sector the
		// user erased back to its ROM bytes. Sparse factory-relative states remain the
		// normal compact representation once the initialized baseline is known.
		const bool completeImage = _factoryFlashBaseline == _romBaseline;
		if(!makeFlashOverlay(overlay, _flashData, _factoryFlashBaseline,
			_romBaseline, completeImage))
			return false;
		return encodeState(_state, _patchRam, overlay, _romBaseline, _model, _type,
			_plusDrive);
	}

	bool encodeStateWithFactoryBaseline(std::vector<uint8_t>& _state,
		const std::vector<uint8_t>& _patchRam,
		const std::vector<uint8_t>& _flashData,
		const std::vector<uint8_t>& _factoryFlashBaseline,
		const std::vector<uint8_t>& _romBaseline,
		const MachineModel _model, const synthLib::StateType _type,
		const std::vector<uint8_t>& _plusDrive)
	{
		FlashSectorOverlay overlay;
		if(!makeFlashOverlay(overlay, _flashData, _factoryFlashBaseline,
			_romBaseline, false))
			return false;
		return encodeState(_state, _patchRam, overlay, _romBaseline, _model, _type,
			_plusDrive);
	}

	bool encodeState(std::vector<uint8_t>& _state,
		const std::vector<uint8_t>& _patchRam,
		const FlashSectorOverlay& _flashOverlay,
		const std::vector<uint8_t>& _romBaseline,
		const MachineModel _model, const synthLib::StateType _type,
		const std::vector<uint8_t>& _plusDrive)
	{
		const bool hasPlusDrive = !_plusDrive.empty();
		if(_model != MachineModel::Machinedrum
			|| _patchRam.size() != g_patchRamStateSize || !validStateType(_type)
			|| !validFlashOverlay(_flashOverlay, _romBaseline)
			|| _flashOverlay.sectors.size() > std::numeric_limits<uint16_t>::max()
			|| (hasPlusDrive
				&& !validPlusDrivePayload(_plusDrive.data(), _plusDrive.size())))
			return false;

		const auto originalSize = _state.size();
		const auto entrySize = static_cast<size_t>(g_sectorEntryHeaderSize)
			+ g_uwFlashSectorSize;
		const auto headerSize = hasPlusDrive
			? g_plusDriveHeaderSize : g_version3HeaderSize;
		_state.reserve(originalSize + headerSize + _patchRam.size()
			+ _flashOverlay.sectors.size() * entrySize + _plusDrive.size());
		_state.insert(_state.end(), g_magic.begin(), g_magic.end());
		appendU16(_state, hasPlusDrive ? g_version5 : g_version4);
		appendU16(_state, headerSize);
		_state.push_back(modelTag(_model));
		_state.push_back(static_cast<uint8_t>(_type));
		appendU16(_state, hasPlusDrive ? g_plusDriveFlags : g_version3FlashFlag);
		appendU32(_state, static_cast<uint32_t>(_patchRam.size()));
		appendU32(_state, crc32(_patchRam.data(), _patchRam.size()));
		appendU64(_state, _flashOverlay.romFingerprint);
		appendU64(_state, _flashOverlay.baselineFingerprint);
		appendU32(_state, _flashOverlay.flashSize);
		appendU32(_state, g_uwFlashSectorSize);
		appendU16(_state, static_cast<uint16_t>(_flashOverlay.sectors.size()));
		appendU16(_state, 0);
		const auto overlayCrcOffset = _state.size();
		appendU32(_state, 0);
		if(hasPlusDrive)
		{
			appendU32(_state, static_cast<uint32_t>(_plusDrive.size()));
			appendU32(_state, crc32(_plusDrive.data(), _plusDrive.size()));
		}
		_state.insert(_state.end(), _patchRam.begin(), _patchRam.end());
		const auto overlayOffset = _state.size();
		appendFlashEntries(_state, _flashOverlay);
		writeU32(_state, overlayCrcOffset, flashStateCrc(_state, originalSize,
			overlayOffset, _state.size() - overlayOffset));
		if(hasPlusDrive)
			_state.insert(_state.end(), _plusDrive.begin(), _plusDrive.end());
		return true;
	}

	bool decodeState(std::vector<uint8_t>& _patchRam, const std::vector<uint8_t>& _state,
		const MachineModel _expectedModel, const synthLib::StateType _expectedType)
	{
		return decodeVersion1(_patchRam, _state, _expectedModel, _expectedType);
	}

	bool decodeState(DecodedState& _decoded, const std::vector<uint8_t>& _state,
		const std::vector<uint8_t>& _romBaseline,
		const MachineModel _expectedModel, const synthLib::StateType _expectedType)
	{
		if(!validStateType(_expectedType) || _state.size() < 8 || !hasMagic(_state))
			return false;
		if(readU16(_state, 4) == g_version1)
		{
			DecodedState decoded;
			if(!decodeVersion1(decoded.patchRam, _state, _expectedModel, _expectedType))
				return false;
			_decoded = std::move(decoded);
			return true;
		}
		if(readU16(_state, 4) == g_version2 || readU16(_state, 4) == g_version6)
			return decodeVersion2(_decoded, _state, _romBaseline, _expectedModel, _expectedType);
		const auto version = readU16(_state, 4);
		if(version != g_version3 && version != g_version4 && version != g_version5)
			return false;
		// Unreleased-line alpha.7/alpha.8 builds wrote +Drive states as version 4
		// with the 60-byte header and an overlay-only flash CRC. They remain
		// readable; the current release's version 4 uses the 52-byte header.
		const bool legacyPlusDrive = version == g_version4 && _state.size() >= 8
			&& readU16(_state, 6) == g_plusDriveHeaderSize;
		const bool hasPlusDrive = version == g_version5 || legacyPlusDrive;
		const auto headerSize = hasPlusDrive
			? g_plusDriveHeaderSize : g_version3HeaderSize;
		if(_state.size() < headerSize
			|| readU16(_state, 6) != headerSize
			|| _expectedModel != MachineModel::Machinedrum
			|| _state[8] != modelTag(_expectedModel)
			|| _state[9] != static_cast<uint8_t>(_expectedType)
			|| readU16(_state, 10)
				!= (hasPlusDrive ? g_plusDriveFlags : g_version3FlashFlag))
			return false;

		const auto patchSize = readU32(_state, 12);
		const auto flashSize = readU32(_state, 36);
		const auto sectorSize = readU32(_state, 40);
		const auto sectorCount = readU16(_state, 44);
		if(patchSize != g_patchRamStateSize || readU16(_state, 46) != 0
			|| _romBaseline.size() != g_romSize || flashSize != g_romSize
			|| sectorSize != g_uwFlashSectorSize
			|| (flashSize % sectorSize) != 0
			|| sectorCount > flashSize / sectorSize
			|| readU64(_state, 20) != fingerprint(_romBaseline))
			return false;

		const auto entrySize = static_cast<size_t>(g_sectorEntryHeaderSize) + sectorSize;
		const auto flashEntriesSize = static_cast<size_t>(sectorCount) * entrySize;
		const size_t plusDriveSize = hasPlusDrive ? readU32(_state, 52) : 0;
		if(hasPlusDrive && (plusDriveSize < g_plusDriveMinimumSize
			|| plusDriveSize > g_plusDriveMaxSerializedBytes))
			return false;
		const auto expectedSize = static_cast<size_t>(headerSize) + patchSize
			+ flashEntriesSize + plusDriveSize;
		if(_state.size() != expectedSize)
			return false;
		const auto* const patch = _state.data() + headerSize;
		if(readU32(_state, 16) != crc32(patch, patchSize))
			return false;
		const auto overlayOffset = static_cast<size_t>(headerSize) + patchSize;
		const auto expectedFlashCrc = version == g_version3 || legacyPlusDrive
			? crc32(_state.data() + overlayOffset, flashEntriesSize)
			: flashStateCrc(_state, 0, overlayOffset, flashEntriesSize);
		if(readU32(_state, 48) != expectedFlashCrc)
			return false;
		const auto plusDriveOffset = overlayOffset + flashEntriesSize;
		if(hasPlusDrive)
		{
			const auto* const plusDrive = _state.data() + plusDriveOffset;
			if(readU32(_state, 56) != crc32(plusDrive, plusDriveSize)
				|| !validPlusDrivePayload(plusDrive, plusDriveSize))
				return false;
		}

		DecodedState decoded;
		decoded.patchRam.assign(patch, patch + patchSize);
		decoded.flashOverlay.romFingerprint = readU64(_state, 20);
		decoded.flashOverlay.baselineFingerprint = readU64(_state, 28);
		decoded.flashOverlay.flashSize = flashSize;
		decoded.containsFlash = true;
		if(!decodeFlashEntries(decoded.flashOverlay, _state, overlayOffset, sectorCount))
			return false;
		if(hasPlusDrive)
		{
			decoded.plusDrive.assign(
				_state.begin() + static_cast<std::ptrdiff_t>(plusDriveOffset),
				_state.end());
			decoded.containsPlusDrive = true;
		}
		_decoded = std::move(decoded);
		return true;
	}

	bool replacePlusDriveState(std::vector<uint8_t>& _state,
		const std::vector<uint8_t>& _plusDrive)
	{
		// Version 5 replaces its payload; version 4 (no +Drive) is upgraded. Both
		// use the same header-bound flash CRC, so no other bytes change.
		if(_state.size() < g_version3HeaderSize || !hasMagic(_state)
			|| _state[8] != modelTag(MachineModel::Machinedrum)
			|| !validStateType(static_cast<synthLib::StateType>(_state[9]))
			|| !validPlusDrivePayload(_plusDrive.data(), _plusDrive.size()))
			return false;
		const auto version = readU16(_state, 4);
		const bool upgrade = version == g_version4
			&& readU16(_state, 6) == g_version3HeaderSize
			&& readU16(_state, 10) == g_version3FlashFlag;
		const bool replace = version == g_version5 && _state.size() >= g_plusDriveHeaderSize
			&& readU16(_state, 6) == g_plusDriveHeaderSize
			&& readU16(_state, 10) == g_plusDriveFlags;
		if(!upgrade && !replace)
			return false;

		const size_t headerSize = replace ? g_plusDriveHeaderSize : g_version3HeaderSize;
		const auto patchSize = readU32(_state, 12);
		const auto flashSize = readU32(_state, 36);
		const auto sectorSize = readU32(_state, 40);
		const auto sectorCount = readU16(_state, 44);
		const size_t oldPlusDriveSize = replace ? readU32(_state, 52) : 0;
		if(patchSize != g_patchRamStateSize || flashSize != g_romSize
			|| sectorSize != g_uwFlashSectorSize || readU16(_state, 46) != 0
			|| sectorCount > flashSize / sectorSize
			|| (replace && (oldPlusDriveSize < g_plusDriveMinimumSize
				|| oldPlusDriveSize > g_plusDriveMaxSerializedBytes)))
			return false;
		const auto entrySize = static_cast<size_t>(g_sectorEntryHeaderSize) + sectorSize;
		const auto overlaySize = static_cast<size_t>(sectorCount) * entrySize;
		const auto patchOffset = headerSize;
		const auto overlayOffset = patchOffset + patchSize;
		const auto plusDriveOffset = overlayOffset + overlaySize;
		if(_state.size() != plusDriveOffset + oldPlusDriveSize
			|| readU32(_state, 16) != crc32(_state.data() + patchOffset, patchSize)
			|| readU32(_state, 48)
				!= flashStateCrc(_state, 0, overlayOffset, overlaySize)
			|| (replace && (readU32(_state, 56)
				!= crc32(_state.data() + plusDriveOffset, oldPlusDriveSize)
				|| !validPlusDrivePayload(_state.data() + plusDriveOffset,
					oldPlusDriveSize))))
			return false;

		std::vector<uint8_t> updated;
		updated.reserve(g_plusDriveHeaderSize + patchSize + overlaySize + _plusDrive.size());
		updated.assign(_state.begin(), _state.begin() + g_version3HeaderSize);
		updated[4] = 0;
		updated[5] = static_cast<uint8_t>(g_version5);
		updated[6] = 0;
		updated[7] = static_cast<uint8_t>(g_plusDriveHeaderSize);
		updated[10] = 0;
		updated[11] = static_cast<uint8_t>(g_plusDriveFlags);
		appendU32(updated, static_cast<uint32_t>(_plusDrive.size()));
		appendU32(updated, crc32(_plusDrive.data(), _plusDrive.size()));
		updated.insert(updated.end(),
			_state.begin() + static_cast<std::ptrdiff_t>(patchOffset),
			_state.begin() + static_cast<std::ptrdiff_t>(plusDriveOffset));
		updated.insert(updated.end(), _plusDrive.begin(), _plusDrive.end());
		_state.swap(updated);
		return true;
	}

	bool applyFlashOverlay(std::vector<uint8_t>& _flashData,
		const FlashSectorOverlay& _overlay,
		const std::vector<uint8_t>& _factoryFlashBaseline,
		const std::vector<uint8_t>& _romBaseline)
	{
		const bool factoryRelative = _factoryFlashBaseline.size() == _overlay.flashSize
			&& _overlay.baselineFingerprint == fingerprint(_factoryFlashBaseline);
		// Older first-run fallback states are sparse relative to the ROM. New fallback
		// states carry every sector so ROM-equal deletions are explicit and the image
		// can be materialized before firmware starts. The ROM fingerprint still binds
		// either representation to the exact firmware during decode.
		const bool romRelative = _romBaseline.size() == _overlay.flashSize
			&& _overlay.romFingerprint == fingerprint(_romBaseline)
			&& _overlay.baselineFingerprint == _overlay.romFingerprint;
		const bool completeImage = _overlay.sectors.size()
			== _overlay.flashSize / g_uwFlashSectorSize;
		if(!_overlay.valid || _factoryFlashBaseline.size() != _overlay.flashSize
			|| (!factoryRelative && !romRelative && !completeImage)
			|| _overlay.sectors.size() * static_cast<size_t>(g_uwFlashSectorSize)
				!= _overlay.data.size())
			return false;
		auto flash = _factoryFlashBaseline;
		for(size_t i = 0; i < _overlay.sectors.size(); ++i)
		{
			const auto sector = _overlay.sectors[i];
			if(sector >= flash.size() / g_uwFlashSectorSize
				|| (i && sector <= _overlay.sectors[i - 1]))
				return false;
			const auto destination = static_cast<size_t>(sector) * g_uwFlashSectorSize;
			const auto source = i * static_cast<size_t>(g_uwFlashSectorSize);
			std::copy_n(_overlay.data.begin() + source, g_uwFlashSectorSize,
				flash.begin() + destination);
		}
		_flashData.swap(flash);
		return true;
	}

	bool encodeFactoryFlashCache(std::vector<uint8_t>& _cache,
		const std::vector<uint8_t>& _flashData,
		const std::vector<uint8_t>& _romBaseline)
	{
		FlashSectorOverlay overlay;
		if(!makeFlashOverlay(overlay, _flashData, _romBaseline, _romBaseline))
			return false;
		const auto originalSize = _cache.size();
		_cache.reserve(originalSize + g_cacheHeaderSize + overlay.data.size()
			+ overlay.sectors.size() * g_sectorEntryHeaderSize);
		_cache.insert(_cache.end(), g_cacheMagic.begin(), g_cacheMagic.end());
		appendU16(_cache, g_cacheVersion);
		appendU16(_cache, g_cacheHeaderSize);
		appendU64(_cache, overlay.romFingerprint);
		appendU64(_cache, fingerprint(_flashData));
		appendU32(_cache, static_cast<uint32_t>(_flashData.size()));
		appendU32(_cache, g_uwFlashSectorSize);
		appendU16(_cache, static_cast<uint16_t>(overlay.sectors.size()));
		appendU16(_cache, 0);
		appendFlashEntries(_cache, overlay);
		return true;
	}

	bool decodeFactoryFlashCache(std::vector<uint8_t>& _flashData,
		const std::vector<uint8_t>& _cache,
		const std::vector<uint8_t>& _romBaseline)
	{
		if(_romBaseline.size() != g_romSize || _cache.size() < g_cacheHeaderSize
			|| !std::equal(g_cacheMagic.begin(), g_cacheMagic.end(), _cache.begin())
			|| readU16(_cache, 4) != g_cacheVersion
			|| readU16(_cache, 6) != g_cacheHeaderSize
			|| readU64(_cache, 8) != fingerprint(_romBaseline)
			|| readU32(_cache, 24) != g_romSize
			|| readU32(_cache, 28) != g_uwFlashSectorSize
			|| readU16(_cache, 34) != 0)
			return false;
		const auto sectorCount = readU16(_cache, 32);
		const auto entrySize = static_cast<size_t>(g_sectorEntryHeaderSize)
			+ g_uwFlashSectorSize;
		if(sectorCount > g_romSize / g_uwFlashSectorSize
			|| _cache.size() != static_cast<size_t>(g_cacheHeaderSize)
				+ static_cast<size_t>(sectorCount) * entrySize)
			return false;
		FlashSectorOverlay overlay;
		overlay.romFingerprint = readU64(_cache, 8);
		overlay.baselineFingerprint = overlay.romFingerprint;
		overlay.flashSize = g_romSize;
		if(!decodeFlashEntries(overlay, _cache, g_cacheHeaderSize, sectorCount))
			return false;
		std::vector<uint8_t> decoded;
		if(!applyFlashOverlay(decoded, overlay, _romBaseline)
			|| fingerprint(decoded) != readU64(_cache, 16))
			return false;
		_flashData.swap(decoded);
		return true;
	}
}
