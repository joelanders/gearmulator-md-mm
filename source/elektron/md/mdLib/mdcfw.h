#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "mdtypes.h"

namespace md::cfw
{
	// emuyia's custom firmwares for the Machinedrum and Monomachine ship as recipes
	// (recipe.json inside an "ems-firmware-patch-v1" .patch.zip). A recipe holds her own
	// bytes and instructions that copy ranges of the official OS, which never ships with it.
	// The official OS update image sits decoded at ROM 0x4000 of the 8 MiB dump both machines
	// use, so the recipe's input is already in the user's ROM, and the patched image goes back
	// to the same place, as the update would write it on the machine.
	//
	// Schema 1 recipes describe NRV2B blocks by their plain contents. NRV2B has many valid
	// encodings and hers is not published, so the image built here differs from hers byte for
	// byte but decodes to the same contents in the same flash slots. Every block is decoded
	// again and compared before the image is accepted.
	//
	// Schema 3 recipes carry the parse of every LZMA block. Encoding it gives her image
	// exactly, which is checked against the recipe's SHA-256.

	constexpr uint32_t g_osImageRomOffset = 0x4000;	// the decoded OS update image starts here
	constexpr uint32_t g_osImageRomEnd = 0x100000;	// erased flash in both official dumps up to here

	struct RecipeInfo
	{
		MachineModel model = MachineModel::Machinedrum;
		uint32_t schemaVersion = 0;
		std::string name;				// output file name without ".syx", such as "mm-26B09-064230-beta"
		uint32_t sourceFlashSize = 0;
		std::string sourceFlashSha256;
		uint32_t outputFlashSize = 0;
		std::string outputFlashSha256;	// equals the built image for schema 3 only
	};

	// Reads the header of a recipe without building anything.
	bool readRecipeInfo(RecipeInfo& _info, const std::string& _recipeJson, std::string& _error);

	// Builds the patched 8 MiB image from an official one. _out is not changed on failure,
	// which happens when the official image is not the one the recipe was made for, the recipe
	// is malformed or uses something this reader does not know, or the result fails a check.
	bool applyRecipe(std::vector<uint8_t>& _out, const std::vector<uint8_t>& _stockRom,
		const std::string& _recipeJson, std::string& _error);

	// Only for tests: the LZMA packet encoder with the properties schema 3 uses
	// (lc 0, lp 0, pb 1, end marker, no header). _decisions is the recipe's parse.
	bool encodeLzmaPackets(std::vector<uint8_t>& _out, const std::vector<uint8_t>& _plain,
		const std::vector<uint8_t>& _decisions, std::string& _error);
}
