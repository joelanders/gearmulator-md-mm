#pragma once

#include <array>
#include <cstdint>

#include "mdLib/mdtypes.h"

namespace mdJucePlugin
{
	// A machine as the kit names it: the id a kit stores per track, its name as the machine shows it, and its eight
	// synthesis knobs in sentence case (UTF-8; nullptr where the machine has no knob).
	struct MachineInfo
	{
		uint16_t id;
		const char* name;
		std::array<const char*, 8> knobs;
	};

	// nullptr for an id the table does not know.
	const MachineInfo* findMachine(md::MachineModel _model, uint16_t _id);
}
