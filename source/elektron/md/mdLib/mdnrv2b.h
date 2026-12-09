#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace md::nrv2b
{
	// UCL NRV2B with an 8-bit bit buffer, the format the Machinedrum and
	// Monomachine boot loaders decompress (routine at ROM 0x1c4).
	struct DecodeResult
	{
		std::vector<uint8_t> plain;
		size_t end = 0;	// offset just past the end marker
	};

	// Decodes the stream starting at _src[_pos]; nullopt if it is malformed.
	std::optional<DecodeResult> decode(const std::vector<uint8_t>& _src, size_t _pos,
		size_t _maxPlain = 64u << 20);

	enum class Parse
	{
		Optimal,	// shortest bit cost
		Greedy,
	};

	std::vector<uint8_t> encode(const std::vector<uint8_t>& _plain, Parse _parse = Parse::Optimal);
}
