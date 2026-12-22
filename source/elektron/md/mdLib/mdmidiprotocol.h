#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

#include "mdtypes.h"

namespace md::midiProtocol
{
	// The payload of an Elektron SET STATUS message, without the F0/F7 wrapper so
	// it can be handed straight to juce::MidiMessage::createSysExMessage.
	using SysexBody = std::array<uint8_t, 8>;

	// Elektron command 0x71 is SET STATUS on both machines; only the product id differs.
	constexpr SysexBody setStatus(const MachineModel _model, const uint8_t _parameter, const uint8_t _value)
	{
		const auto product = _model == MachineModel::Monomachine ? uint8_t{0x03} : uint8_t{0x02};
		return { 0x00, 0x20, 0x3c, product, 0x00, 0x71, _parameter, _value };
	}

	// Status parameter 0x04 is CURRENT PATTERN.
	constexpr SysexBody selectPattern(const MachineModel _model, const int _pattern)
	{
		return setStatus(_model, 0x04, static_cast<uint8_t>(std::clamp(_pattern, 0, 127)));
	}

	// Machinedrum manual, Appendix C: status parameter 0x22 is CURRENT TRACK.
	constexpr SysexBody selectTrack(const int _track)
	{
		return setStatus(MachineModel::Machinedrum, 0x22, static_cast<uint8_t>(std::clamp(_track, 0, 15)));
	}

	// Status parameter 0x02 is CURRENT KIT: the kit is loaded into the working kit, as LOAD KIT (0x58) does.
	constexpr SysexBody loadKit(const MachineModel _model, const int _kit)
	{
		return setStatus(_model, 0x02, static_cast<uint8_t>(std::clamp(_kit, 0, 63)));
	}

	// Command 0x61 SET TEMPO: bpm x 24 in two 7-bit bytes. The sequencer runs at it at once. The MM leaves its stored
	// copy, the one its global settings keep, at the old tempo.
	constexpr SysexBody setTempo(const MachineModel _model, const int _bpmTimes24)
	{
		const auto product = _model == MachineModel::Monomachine ? uint8_t{0x03} : uint8_t{0x02};
		const auto value = std::clamp(_bpmTimes24, 30 * 24, 300 * 24);
		const auto high = static_cast<uint8_t>(value >> 7);
		const auto low = static_cast<uint8_t>(value & 0x7f);
		return { 0x00, 0x20, 0x3c, product, 0x00, 0x61, high, low };
	}

	// Machinedrum command 0x62 SET LFO PARAM: a track's LFO setting, 0-4 for its track, parameter, two shapes and update
	// mode, in the kit's order.
	constexpr SysexBody setLfo(const int _track, const int _setting, const int _value)
	{
		const auto address = static_cast<uint8_t>(std::clamp(_track, 0, 15) << 3 | (_setting & 7));
		return { 0x00, 0x20, 0x3c, 0x02, 0x00, 0x62, address, static_cast<uint8_t>(_value & 0x7f) };
	}

	// Machinedrum commands 0x5D-0x60: a master effect's parameter, by its place in the kit, which has the gate box
	// before the rhythm echo, then the EQ and the dynamics.
	constexpr SysexBody setEffect(const int _index, const int _value)
	{
		constexpr uint8_t commands[] = { 0x5e, 0x5d, 0x5f, 0x60 };
		const auto index = std::clamp(_index, 0, 31);
		return { 0x00, 0x20, 0x3c, 0x02, 0x00, commands[index / 8], static_cast<uint8_t>(index % 8),
			static_cast<uint8_t>(_value & 0x7f) };
	}

	using AssignMachineBody = std::array<uint8_t, 10>;

	// Command 0x5B ASSIGN MACHINE, which rebuilds the track's voice; writing a machine id into the working kit does
	// not. Both machines set the synthesis page to the machine's defaults; with _init the MD also resets the effects
	// page, the MM every page. The MD takes the machine as seven bits and a flag for ids 128 and up (the UW table); the
	// MM ignores the last byte.
	constexpr AssignMachineBody assignMachine(const MachineModel _model, const int _track, const int _machine,
		const bool _init)
	{
		const auto track = static_cast<uint8_t>(std::clamp(_track, 0, 15));
		const auto machine = static_cast<uint8_t>(_machine & 0x7f);
		const auto init = static_cast<uint8_t>(_init ? 1 : 0);
		if(_model == MachineModel::Monomachine)
			return { 0x00, 0x20, 0x3c, 0x03, 0x00, 0x5b, track, machine, init, 0x00 };
		return { 0x00, 0x20, 0x3c, 0x02, 0x00, 0x5b, track, machine, static_cast<uint8_t>(_machine >> 7 & 1), init };
	}
}
