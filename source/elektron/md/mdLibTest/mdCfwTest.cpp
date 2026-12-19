// Custom firmware recipes (mdcfw.h) on synthetic images: no Elektron firmware is needed.

#include "baseLib/sha256.h"
#include "mdLib/mdcfw.h"
#include "mdLib/mdnrv2b.h"
#include "mdLib/mdromloader.h"
#include "mdLib/mdstate.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
	int g_failures = 0;

	void check(const bool _condition, const char* const _message)
	{
		std::printf("[%s] %s\n", _condition ? "PASS" : "FAIL", _message);
		if(!_condition)
			++g_failures;
	}

	std::vector<uint8_t> pseudoText(const size_t _size, uint32_t _seed)
	{
		// Repetitive enough to give matches of every length, random enough to need literals.
		static const char* const words[] = {"kit ", "pattern ", "song ", "track ", "lfo ", "machine ",
			"tempo ", "swing ", "accent ", "slide ", "\x00\x00\x00\x00", "\xff\xff"};
		std::vector<uint8_t> out;
		while(out.size() < _size)
		{
			_seed = _seed * 1664525u + 1013904223u;
			const auto* w = words[(_seed >> 24) % 12];
			const size_t len = (_seed >> 24) % 12 == 10 ? 4 : (_seed >> 24) % 12 == 11 ? 2 : std::string(w).size();
			out.insert(out.end(), w, w + len);
			if(((_seed >> 16) & 7) == 0)
				out.push_back(static_cast<uint8_t>(_seed >> 8));
		}
		out.resize(_size);
		return out;
	}

	std::string sha256(const std::vector<uint8_t>& _data)
	{
		return baseLib::SHA256(_data).toString();
	}

	std::string base64(const std::vector<uint8_t>& _data)
	{
		static const char* const alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		std::string out;
		for(size_t i = 0; i < _data.size(); i += 3)
		{
			uint32_t v = static_cast<uint32_t>(_data[i]) << 16;
			if(i + 1 < _data.size())
				v |= static_cast<uint32_t>(_data[i + 1]) << 8;
			if(i + 2 < _data.size())
				v |= _data[i + 2];
			out.push_back(alphabet[(v >> 18) & 63]);
			out.push_back(alphabet[(v >> 12) & 63]);
			out.push_back(i + 1 < _data.size() ? alphabet[(v >> 6) & 63] : '=');
			out.push_back(i + 2 < _data.size() ? alphabet[v & 63] : '=');
		}
		return out;
	}

	void writeBE32(std::vector<uint8_t>& _data, const size_t _pos, const uint32_t _value)
	{
		_data[_pos] = static_cast<uint8_t>(_value >> 24);
		_data[_pos + 1] = static_cast<uint8_t>(_value >> 16);
		_data[_pos + 2] = static_cast<uint8_t>(_value >> 8);
		_data[_pos + 3] = static_cast<uint8_t>(_value);
	}

	uint32_t readBE32(const std::vector<uint8_t>& _data, const size_t _pos)
	{
		return (static_cast<uint32_t>(_data[_pos]) << 24) | (static_cast<uint32_t>(_data[_pos + 1]) << 16)
			| (static_cast<uint32_t>(_data[_pos + 2]) << 8) | _data[_pos + 3];
	}

	// ----------------------------------------------------------------------------------------------------
	// An LZMA decoder (lc 0, lp 0, pb 1, end marker), written from the format description and independent
	// of the encoder under test.

	class LzmaDecoder
	{
	public:
		explicit LzmaDecoder(const std::vector<uint8_t>& _in) : m_in(_in)
		{
			m_isMatch.fill(1024); m_isRep.fill(1024); m_g0.fill(1024); m_g1.fill(1024); m_g2.fill(1024);
			m_rep0Long.fill(1024); m_literal.fill(1024); m_special.fill(1024); m_align.fill(1024);
			for(auto& s : m_slot)
				s.fill(1024);
		}

		bool decode(std::vector<uint8_t>& _out)
		{
			if(m_in.size() < 5 || m_in[0] != 0)
				return false;
			for(int i = 1; i < 5; ++i)
				m_code = (m_code << 8) | m_in[i];
			m_pos = 5;
			uint32_t state = 0;
			std::array<uint32_t, 4> reps{};
			for(;;)
			{
				if(m_bad || _out.size() > (16u << 20))
					return false;
				const uint32_t ps = _out.size() & 1;
				if(!bit(m_isMatch[state * 16 + ps]))
				{
					uint32_t sym = 1;
					if(state < 7)
					{
						while(sym < 0x100)
							sym = (sym << 1) | bit(m_literal[sym]);
					}
					else
					{
						uint32_t matchByte = _out[_out.size() - reps[0] - 1];
						while(sym < 0x100)
						{
							const uint32_t mb = (matchByte >> 7) & 1;
							matchByte <<= 1;
							const uint32_t b = bit(m_literal[((1 + mb) << 8) + sym]);
							sym = (sym << 1) | b;
							if(mb != b)
							{
								while(sym < 0x100)
									sym = (sym << 1) | bit(m_literal[sym]);
								break;
							}
						}
					}
					_out.push_back(static_cast<uint8_t>(sym));
					state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
					continue;
				}
				uint32_t len;
				if(bit(m_isRep[state]))
				{
					if(reps[0] >= _out.size())
						return false;
					if(!bit(m_g0[state]))
					{
						if(!bit(m_rep0Long[state * 16 + ps]))
						{
							state = state < 7 ? 9 : 11;
							_out.push_back(_out[_out.size() - reps[0] - 1]);
							continue;
						}
					}
					else
					{
						uint32_t d;
						if(!bit(m_g1[state]))
						{
							d = reps[1];
						}
						else
						{
							if(!bit(m_g2[state]))
							{
								d = reps[2];
							}
							else
							{
								d = reps[3];
								reps[3] = reps[2];
							}
							reps[2] = reps[1];
						}
						reps[1] = reps[0];
						reps[0] = d;
					}
					len = length(m_repLen, ps);
					state = state < 7 ? 8 : 11;
				}
				else
				{
					reps[3] = reps[2]; reps[2] = reps[1]; reps[1] = reps[0];
					len = length(m_matchLen, ps);
					state = state < 7 ? 7 : 10;
					const uint32_t lenState = std::min<uint32_t>(len, 5) - 2;
					const uint32_t slot = tree(m_slot[lenState].data(), 6);
					uint32_t d;
					if(slot < 4)
					{
						d = slot;
					}
					else
					{
						const uint32_t footer = (slot >> 1) - 1;
						d = (2 | (slot & 1)) << footer;
						if(slot < 14)
						{
							d += reverseTree(m_special.data(), static_cast<int64_t>(d) - slot - 1, footer);
						}
						else
						{
							d += direct(footer - 4) << 4;
							d += reverseTree(m_align.data(), 0, 4);
						}
					}
					if(d == 0xffffffffu)
						return !m_bad;
					reps[0] = d;
				}
				if(reps[0] >= _out.size())
					return false;
				for(uint32_t i = 0; i < len; ++i)
					_out.push_back(_out[_out.size() - reps[0] - 1]);
			}
		}

	private:
		struct Len
		{
			std::array<uint16_t, 2> choice{1024, 1024};
			std::array<std::array<uint16_t, 8>, 16> low{};
			std::array<std::array<uint16_t, 8>, 16> mid{};
			std::array<uint16_t, 256> high{};
			Len()
			{
				for(auto& a : low)
					a.fill(1024);
				for(auto& a : mid)
					a.fill(1024);
				high.fill(1024);
			}
		};

		uint32_t next()
		{
			if(m_pos >= m_in.size())
			{
				m_bad = true;
				return 0;
			}
			return m_in[m_pos++];
		}

		void normalize()
		{
			if(m_range < (1u << 24))
			{
				m_range <<= 8;
				m_code = (m_code << 8) | next();
			}
		}

		uint32_t bit(uint16_t& _p)
		{
			const uint32_t bound = (m_range >> 11) * _p;
			uint32_t b;
			if(m_code < bound)
			{
				m_range = bound;
				_p = static_cast<uint16_t>(_p + ((2048 - _p) >> 5));
				b = 0;
			}
			else
			{
				m_range -= bound;
				m_code -= bound;
				_p = static_cast<uint16_t>(_p - (_p >> 5));
				b = 1;
			}
			normalize();
			return b;
		}

		uint32_t direct(uint32_t _bits)
		{
			uint32_t v = 0;
			while(_bits--)
			{
				m_range >>= 1;
				uint32_t b = 0;
				if(m_code >= m_range)
				{
					m_code -= m_range;
					b = 1;
				}
				v = (v << 1) | b;
				normalize();
			}
			return v;
		}

		uint32_t tree(uint16_t* _p, const uint32_t _bits)
		{
			uint32_t m = 1;
			for(uint32_t i = 0; i < _bits; ++i)
				m = (m << 1) | bit(_p[m]);
			return m - (1u << _bits);
		}

		uint32_t reverseTree(uint16_t* _p, const int64_t _base, const uint32_t _bits)
		{
			uint32_t m = 1, v = 0;
			for(uint32_t i = 0; i < _bits; ++i)
			{
				const uint32_t b = bit(_p[_base + m]);
				m = (m << 1) | b;
				v |= b << i;
			}
			return v;
		}

		uint32_t length(Len& _l, const uint32_t _ps)
		{
			if(!bit(_l.choice[0]))
				return 2 + tree(_l.low[_ps].data(), 3);
			if(!bit(_l.choice[1]))
				return 10 + tree(_l.mid[_ps].data(), 3);
			return 18 + tree(_l.high.data(), 8);
		}

		const std::vector<uint8_t>& m_in;
		size_t m_pos = 0;
		uint32_t m_range = 0xffffffffu;
		uint32_t m_code = 0;
		bool m_bad = false;
		std::array<uint16_t, 12 * 16> m_isMatch{};
		std::array<uint16_t, 12> m_isRep{}, m_g0{}, m_g1{}, m_g2{};
		std::array<uint16_t, 12 * 16> m_rep0Long{};
		std::array<uint16_t, 0x300> m_literal{};
		std::array<std::array<uint16_t, 64>, 4> m_slot{};
		std::array<uint16_t, 115> m_special{};
		std::array<uint16_t, 16> m_align{};
		Len m_matchLen, m_repLen;
	};

	// ----------------------------------------------------------------------------------------------------
	// A parse in the recipe's decision format, made the simple way: rep0 first, then the longest match
	// found by a short search, else literals.

	void putVarint(std::vector<uint8_t>& _out, uint64_t _v)
	{
		do
		{
			uint8_t b = _v & 0x7f;
			_v >>= 7;
			if(_v)
				b |= 0x80;
			_out.push_back(b);
		}
		while(_v);
	}

	std::vector<uint8_t> makeDecisions(const std::vector<uint8_t>& _plain)
	{
		std::vector<uint8_t> out;
		std::array<size_t, 4> reps{1, 1, 1, 1};
		size_t pos = 0;
		size_t literals = 0;
		auto flushLiterals = [&]
		{
			while(literals)
			{
				const size_t n = std::min<size_t>(literals, 1u << 20);
				putVarint(out, static_cast<uint64_t>(n - 1) << 2);
				literals -= n;
			}
		};
		auto matchLen = [&](const size_t _dist)
		{
			size_t n = 0;
			while(pos + n < _plain.size() && n < 273 && _plain[pos + n] == _plain[pos + n - _dist])
				++n;
			return n;
		};
		while(pos < _plain.size())
		{
			size_t bestLen = 0, bestDist = 0;
			int bestRep = -1;
			for(int r = 0; r < 4; ++r)
			{
				if(reps[r] <= pos)
				{
					const auto n = matchLen(reps[r]);
					if(n >= 2 && n > bestLen + (r ? 1 : 0))
					{
						bestLen = n;
						bestRep = r;
					}
				}
			}
			for(size_t d = 1; d <= std::min<size_t>(pos, 1024); ++d)
			{
				const auto n = matchLen(d);
				if(n >= 3 && n > bestLen + 1)
				{
					bestLen = n;
					bestDist = d;
					bestRep = -1;
				}
			}
			if(bestLen == 0 && pos && reps[0] <= pos && _plain[pos] == _plain[pos - reps[0]] && literals == 0)
			{
				putVarint(out, 2);	// short rep: index 0, length 1
				++pos;
				continue;
			}
			if(bestLen == 0)
			{
				++literals;
				++pos;
				continue;
			}
			flushLiterals();
			if(bestRep >= 0)
			{
				putVarint(out, 2 | (static_cast<uint64_t>(bestRep) << 2) | (static_cast<uint64_t>(bestLen - 1) << 4));
				const auto d = reps[bestRep];
				for(int i = bestRep; i > 0; --i)
					reps[i] = reps[i - 1];
				reps[0] = d;
			}
			else
			{
				putVarint(out, 1 | (static_cast<uint64_t>(bestLen - 2) << 2));
				putVarint(out, bestDist - 1);
				reps = {bestDist, reps[0], reps[1], reps[2]};
			}
			pos += bestLen;
		}
		flushLiterals();
		return out;
	}

	// ----------------------------------------------------------------------------------------------------

	void testNrv2b()
	{
		const auto plain = pseudoText(70000, 7);
		const auto packed = md::nrv2b::encode(plain);
		const auto decoded = md::nrv2b::decode(packed, 0);
		check(decoded && decoded->plain == plain && decoded->end == packed.size(), "NRV2B round trip");
		check(packed.size() < plain.size() / 2, "NRV2B compresses repetitive data");

		// Every schema-1 custom firmware image, and with it the identity of the projects made with it,
		// depends on these exact bytes. Change the encoder and those projects no longer find their
		// firmware.
		std::printf("       NRV2B golden %s (%zu bytes)\n", sha256(packed).c_str(), packed.size());
		check(sha256(packed) == "1a88a7cffc4f2b2d09781ed32745bffc6f06d693b8991b99f678a10facb14ab7",
			"NRV2B encoder output is unchanged");

		auto broken = packed;
		broken.resize(broken.size() / 2);
		check(!md::nrv2b::decode(broken, 0), "truncated NRV2B stream is rejected");
	}

	void testLzmaPackets()
	{
		const auto plain = pseudoText(50000, 11);
		const auto decisions = makeDecisions(plain);
		std::vector<uint8_t> packed;
		std::string error;
		check(md::cfw::encodeLzmaPackets(packed, plain, decisions, error), "LZMA packets encode");
		std::vector<uint8_t> decoded;
		check(LzmaDecoder(packed).decode(decoded) && decoded == plain, "LZMA packets decode to the plain data");
		std::printf("       LZMA %zu -> %zu bytes, golden %s\n", plain.size(), packed.size(), sha256(packed).c_str());
		check(sha256(packed) == "87c9b897722c79f3b235eef5d0880b0d05587713efca5d0df50d616c53f40cb6",
			"LZMA packet encoder output is unchanged");

		// A parse that does not describe the data is refused.
		auto wrongPlain = plain;
		wrongPlain[1000] ^= 0x55;
		std::vector<uint8_t> unused;
		check(!md::cfw::encodeLzmaPackets(unused, wrongPlain, decisions, error) || [&]
		{
			std::vector<uint8_t> d;
			return LzmaDecoder(unused).decode(d) && d == wrongPlain;
		}(), "LZMA parse that does not match the data is refused or still exact");
		std::vector<uint8_t> shortDecisions(decisions.begin(), decisions.begin() + decisions.size() / 2);
		check(!md::cfw::encodeLzmaPackets(unused, plain, shortDecisions, error), "LZMA parse that stops early is refused");
		std::vector<uint8_t> farMatch;
		putVarint(farMatch, 1);		// match, length 2
		putVarint(farMatch, 100);	// distance 101 at position 0
		check(!md::cfw::encodeLzmaPackets(unused, plain, farMatch, error), "LZMA match before the start is refused");
	}

	// A synthetic official image: OS block at the start of the update image, one more block behind it,
	// erased flash after it.
	struct Stock
	{
		std::vector<uint8_t> rom;
		std::vector<uint8_t> flash;
		std::vector<uint8_t> os;
		std::vector<uint8_t> stream;
		uint32_t streamOffset = 0;
	};

	Stock makeStock()
	{
		Stock s;
		s.os = pseudoText(40000, 3);
		s.stream = pseudoText(9000, 5);
		const auto osPacked = md::nrv2b::encode(s.os);
		const auto streamPacked = md::nrv2b::encode(s.stream);
		const uint32_t osSlot = static_cast<uint32_t>(osPacked.size() + 200);	// room for a patched OS
		s.streamOffset = 8 + osSlot;
		s.flash.assign(8 + osSlot + 8 + streamPacked.size(), 0);
		std::copy(osPacked.begin(), osPacked.end(), s.flash.begin() + 8);
		std::copy(streamPacked.begin(), streamPacked.end(), s.flash.begin() + s.streamOffset + 8);
		auto header = [&](const size_t _pos, const uint32_t _size)
		{
			uint32_t sum = 0;
			for(size_t i = 0; i < _size; ++i)
				sum += s.flash[_pos + 8 + i];
			writeBE32(s.flash, _pos, _size);
			writeBE32(s.flash, _pos + 4, sum);
		};
		header(0, osSlot);
		header(s.streamOffset, static_cast<uint32_t>(streamPacked.size()));
		s.rom.assign(md::g_romSize, 0xff);
		std::copy(s.flash.begin(), s.flash.end(), s.rom.begin() + md::cfw::g_osImageRomOffset);
		return s;
	}

	std::string sourceJson(const Stock& _s)
	{
		return "\"source\": {\"flash_sha256\": \"" + sha256(_s.flash) + "\", \"flash_size\": "
			+ std::to_string(_s.flash.size()) + ", \"os_sha256\": \"" + sha256(_s.os) + "\", \"os_size\": "
			+ std::to_string(_s.os.size()) + ", \"sysex_sha256\": \"0\", \"sysex_size\": 0},\n"
			"\"source_streams\": [{\"id\": \"s0\", \"flash_offset\": " + std::to_string(_s.streamOffset)
			+ ", \"plain_sha256\": \"" + sha256(_s.stream) + "\"}]";
	}

	const std::vector<uint8_t> g_patch = {'C', 'F', 'W', '!', 0x4e, 0x71, 0x4e, 0x75};

	std::string schema3Recipe(const Stock& _s, std::vector<uint8_t>& _expectedFlash, const std::string& _shaOverride = {},
		const size_t _zeroRun = 6)
	{
		// lzma block: OS with a patch in the middle and part of the other block
		std::vector<uint8_t> plain(_s.os.begin(), _s.os.begin() + 20000);
		plain.insert(plain.end(), g_patch.begin(), g_patch.end());
		plain.insert(plain.end(), _s.os.begin() + 20000, _s.os.end());
		plain.insert(plain.end(), _s.stream.begin() + 100, _s.stream.begin() + 3100);
		const auto decisions = makeDecisions(plain);

		std::vector<uint8_t> lz;
		std::string error;
		md::cfw::encodeLzmaPackets(lz, plain, decisions, error);
		_expectedFlash.assign(g_patch.begin(), g_patch.end());
		_expectedFlash.insert(_expectedFlash.end(), lz.begin(), lz.end());
		_expectedFlash.insert(_expectedFlash.end(), _s.flash.begin(), _s.flash.begin() + 8);
		_expectedFlash.insert(_expectedFlash.end(), _zeroRun, 0);

		return "{\n\"device\": \"monomachine\", \"product_id\": 3, \"schema_version\": 3,\n" + sourceJson(_s) + ",\n"
			"\"output\": {\"filename\": \"mm-test-beta.syx\", \"flash_size\": " + std::to_string(_expectedFlash.size())
			+ ", \"flash_sha256\": \"" + (_shaOverride.empty() ? sha256(_expectedFlash) : _shaOverride) + "\"},\n"
			"\"flash\": [\n"
			"  {\"kind\": \"owned\", \"base64\": \"" + base64(g_patch) + "\"},\n"
			"  {\"kind\": \"lzma\", \"decisions\": \"" + base64(decisions) + "\", \"plain\": ["
			"{\"kind\": \"copy_os\", \"offset\": 0, \"length\": 20000}, "
			"{\"kind\": \"owned\", \"base64\": \"" + base64(g_patch) + "\"}, "
			"{\"kind\": \"copy_os\", \"offset\": 20000, \"length\": " + std::to_string(_s.os.size() - 20000) + "}, "
			"{\"kind\": \"copy_stream\", \"stream_id\": \"s0\", \"offset\": 100, \"length\": 3000}]},\n"
			"  {\"kind\": \"copy_flash\", \"offset\": 0, \"length\": 8},\n"
			"  {\"kind\": \"zero\", \"length\": " + std::to_string(_zeroRun) + "}\n"
			"]}\n";
	}

	void testSchema3()
	{
		const auto stock = makeStock();
		std::vector<uint8_t> expected;
		const auto recipe = schema3Recipe(stock, expected);

		md::cfw::RecipeInfo info;
		std::string error;
		check(md::cfw::readRecipeInfo(info, recipe, error) && info.model == md::MachineModel::Monomachine
			&& info.schemaVersion == 3 && info.name == "mm-test-beta" && info.outputFlashSize == expected.size(),
			"schema 3 recipe header reads");

		std::vector<uint8_t> out;
		const bool ok = md::cfw::applyRecipe(out, stock.rom, recipe, error);
		if(!ok)
			std::printf("       %s\n", error.c_str());
		check(ok, "schema 3 recipe builds");
		check(out.size() == md::g_romSize
			&& std::equal(expected.begin(), expected.end(), out.begin() + md::cfw::g_osImageRomOffset),
			"schema 3 image holds the expected update image at 0x4000");
		check(std::equal(out.begin(), out.begin() + md::cfw::g_osImageRomOffset, stock.rom.begin())
			&& std::equal(out.begin() + md::cfw::g_osImageRomEnd, out.end(), stock.rom.begin() + md::cfw::g_osImageRomEnd),
			"schema 3 image leaves the boot loader and everything above the OS region alone");
		const auto end = md::cfw::g_osImageRomOffset + std::max(expected.size(), stock.flash.size());
		check(std::all_of(out.begin() + static_cast<std::ptrdiff_t>(end), out.begin() + md::cfw::g_osImageRomEnd,
			[](const uint8_t _b) { return _b == 0xff; }), "schema 3 image leaves the rest of the OS region erased");

		const std::vector<uint8_t> sentinel = {1, 2, 3};
		auto fail = [&](const std::vector<uint8_t>& _rom, const std::string& _recipe, const char* _what)
		{
			auto o = sentinel;
			std::string e;
			const bool refused = !md::cfw::applyRecipe(o, _rom, _recipe, e) && o == sentinel && !e.empty();
			check(refused, _what);
			if(refused)
				std::printf("       (%s)\n", e.c_str());
		};

		auto otherRom = stock.rom;
		otherRom[md::cfw::g_osImageRomOffset + 5000] ^= 1;
		fail(otherRom, recipe, "a different official image is refused");

		// An image longer than the official one writes into erased flash, which has to be erased.
		std::vector<uint8_t> longer;
		const auto longRecipe = schema3Recipe(stock, longer, {}, stock.flash.size());
		std::vector<uint8_t> longOut;
		check(longer.size() > stock.flash.size() && md::cfw::applyRecipe(longOut, stock.rom, longRecipe, error),
			"an image longer than the official one builds");
		auto usedRom = stock.rom;
		usedRom[md::cfw::g_osImageRomOffset + stock.flash.size() + 3] = 0;
		fail(usedRom, longRecipe, "data where the patched OS would go is refused");

		std::vector<uint8_t> unused;
		fail(stock.rom, schema3Recipe(stock, unused, std::string(64, '0')), "a wrong output checksum is refused");
		fail(stock.rom, "{\"device\": \"monomachine\", \"schema_version\": 3", "truncated JSON is refused");
		fail(stock.rom, "not json", "text that is not JSON is refused");

		auto replaceOnce = [](std::string _s, const std::string& _from, const std::string& _to)
		{
			const auto p = _s.find(_from);
			if(p != std::string::npos)
				_s.replace(p, _from.size(), _to);
			return _s;
		};
		fail(stock.rom, replaceOnce(recipe, "\"schema_version\": 3", "\"schema_version\": 4"), "an unknown recipe format is refused");
		fail(stock.rom, replaceOnce(recipe, "\"monomachine\"", "\"rytm\""), "an unknown device is refused");
		fail(stock.rom, replaceOnce(recipe, "\"kind\": \"zero\", \"length\": 6", "\"kind\": \"poke\", \"length\": 6"),
			"an unknown operation is refused");
		fail(stock.rom, replaceOnce(recipe, "\"offset\": 100, \"length\": 3000", "\"offset\": 100, \"length\": 300000"),
			"a copy outside the official image is refused");
		fail(stock.rom, replaceOnce(recipe, "\"kind\": \"zero\", \"length\": 6", "\"kind\": \"zero\", \"length\": 99999999999"),
			"a huge zero run is refused");
		// Lengths and offsets near 2^64 must not wrap a bounds check
		fail(stock.rom, replaceOnce(recipe, "\"kind\": \"zero\", \"length\": 6",
			"\"kind\": \"zero\", \"length\": 18446744073709551600"), "a zero run whose length wraps is refused");
		fail(stock.rom, replaceOnce(recipe, "\"flash_offset\": " + std::to_string(stock.streamOffset),
			"\"flash_offset\": 18446744073709551612"), "a source stream offset that wraps is refused");
	}

	void testSchema1()
	{
		const auto stock = makeStock();
		std::vector<uint8_t> patchedOs(stock.os.begin(), stock.os.begin() + 30000);
		patchedOs.insert(patchedOs.end(), g_patch.begin(), g_patch.end());
		patchedOs.insert(patchedOs.end(), stock.os.begin() + 30000, stock.os.end());

		const auto streamBlock = stock.flash.size() - stock.streamOffset;
		const std::string recipe = "{\"device\": \"machinedrum\", \"product_id\": 2, \"schema_version\": 1,\n"
			+ sourceJson(stock) + ",\n"
			"\"output\": {\"filename\": \"md-test-beta.syx\", \"flash_size\": 1, \"flash_sha256\": \"unknown\"},\n"
			"\"flash\": [\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"stock_flash\", \"offset\": 0}, \"plain\": ["
			"{\"kind\": \"copy_os\", \"offset\": 0, \"length\": 30000}, "
			"{\"kind\": \"owned\", \"base64\": \"" + base64(g_patch) + "\"}, "
			"{\"kind\": \"copy_os\", \"offset\": 30000, \"length\": " + std::to_string(stock.os.size() - 30000) + "}]},\n"
			"  {\"kind\": \"copy_flash\", \"offset\": " + std::to_string(stock.streamOffset) + ", \"length\": "
			+ std::to_string(streamBlock) + "}\n"
			"]}\n";

		std::vector<uint8_t> out;
		std::string error;
		const bool ok = md::cfw::applyRecipe(out, stock.rom, recipe, error);
		if(!ok)
			std::printf("       %s\n", error.c_str());
		check(ok, "schema 1 recipe builds");
		if(!ok)
			return;
		const std::vector<uint8_t> flash(out.begin() + md::cfw::g_osImageRomOffset, out.begin() + md::cfw::g_osImageRomEnd);
		const auto os = md::nrv2b::decode(flash, 8);
		check(os && os->plain == patchedOs, "schema 1 OS block decodes to the patched OS");
		const uint32_t size = readBE32(flash, 0);
		uint32_t sum = 0;
		for(size_t i = 0; i < size; ++i)
			sum += flash[8 + i];
		check(size == readBE32(stock.flash, 0) && readBE32(flash, 4) == sum,
			"schema 1 block header keeps the official size and sums the new block");
		check(std::equal(flash.begin() + stock.streamOffset, flash.begin() + stock.streamOffset
			+ static_cast<std::ptrdiff_t>(streamBlock), stock.flash.begin() + stock.streamOffset),
			"schema 1 copy keeps its official offset");

		// A block with an official header keeps the official slot: the zero run after it is her padding,
		// and the next block starts where the official one did, whatever length ours has.
		const std::string padded = "{\"device\": \"monomachine\", \"schema_version\": 1,\n" + sourceJson(stock) + ",\n"
			"\"flash\": [\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"stock_flash\", \"offset\": 0}, \"plain\": ["
			"{\"kind\": \"copy_os\", \"offset\": 0, \"length\": 30000}, "
			"{\"kind\": \"owned\", \"base64\": \"" + base64(g_patch) + "\"}, "
			"{\"kind\": \"copy_os\", \"offset\": 30000, \"length\": " + std::to_string(stock.os.size() - 30000) + "}]},\n"
			"  {\"kind\": \"zero\", \"length\": 3},\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"stock_flash\", \"offset\": "
			+ std::to_string(stock.streamOffset) + "}, \"plain\": ["
			"{\"kind\": \"copy_stream\", \"stream_id\": \"s0\", \"offset\": 0, \"length\": " + std::to_string(stock.stream.size()) + "}]},\n"
			"  {\"kind\": \"zero\", \"length\": 1}\n"
			"]}\n";
		std::vector<uint8_t> paddedOut;
		const bool paddedOk = md::cfw::applyRecipe(paddedOut, stock.rom, padded, error);
		if(!paddedOk)
			std::printf("       %s\n", error.c_str());
		const std::vector<uint8_t> paddedFlash(paddedOut.begin() + md::cfw::g_osImageRomOffset,
			paddedOut.begin() + md::cfw::g_osImageRomEnd);
		const auto second = paddedOk ? md::nrv2b::decode(paddedFlash, stock.streamOffset + 8) : std::nullopt;
		check(paddedOk && readBE32(paddedFlash, stock.streamOffset) == readBE32(stock.flash, stock.streamOffset)
			&& second && second->plain == stock.stream,
			"schema 1 block after official-size padding starts where the official block did");

		// A block that does not fit its slot is refused.
		const auto big = pseudoText(5000, 99);
		std::vector<uint8_t> unused;
		const std::string tooBig = "{\"device\": \"machinedrum\", \"schema_version\": 1,\n" + sourceJson(stock) + ",\n"
			"\"flash\": [\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"stock_flash\", \"offset\": 0}, \"plain\": ["
			"{\"kind\": \"copy_os\", \"offset\": 0, \"length\": " + std::to_string(stock.os.size()) + "}, "
			"{\"kind\": \"owned\", \"base64\": \"" + base64(big) + "\"}]},\n"
			"  {\"kind\": \"copy_flash\", \"offset\": " + std::to_string(stock.streamOffset) + ", \"length\": 8}\n"
			"]}\n";
		check(!md::cfw::applyRecipe(unused, stock.rom, tooBig, error) && unused.empty(), "schema 1 block that does not fit is refused");
		std::printf("       (%s)\n", error.c_str());

		// A header offset near 2^64 must not wrap its bounds check
		const std::string wrapped = "{\"device\": \"machinedrum\", \"schema_version\": 1,\n" + sourceJson(stock) + ",\n"
			"\"flash\": [\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"stock_flash\", \"offset\": 18446744073709551612},"
			" \"plain\": [{\"kind\": \"owned\", \"base64\": \"" + base64(g_patch) + "\"}]}\n"
			"]}\n";
		check(!md::cfw::applyRecipe(unused, stock.rom, wrapped, error) && unused.empty(),
			"schema 1 header offset that wraps is refused");
		std::printf("       (%s)\n", error.c_str());

		// All compressed blocks together are bounded, so a recipe cannot keep the build busy for long. Each of these
		// is small enough and compresses to almost nothing, but together they hold more than a firmware can.
		const std::string tooMuch = "{\"device\": \"machinedrum\", \"schema_version\": 1,\n" + sourceJson(stock) + ",\n"
			"\"flash\": [\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"zero\"}, \"plain\": ["
			"{\"kind\": \"owned\", \"base64\": \"" + base64(g_patch) + "\"}]},\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"zero\"}, \"plain\": ["
			"{\"kind\": \"zero\", \"length\": " + std::to_string(4u << 20) + "}]}\n"
			"]}\n";
		check(!md::cfw::applyRecipe(unused, stock.rom, tooMuch, error) && unused.empty(),
			"schema 1 compressed blocks larger than a firmware together are refused");
		std::printf("       (%s)\n", error.c_str());

		// The same for the bytes that are not compressed
		std::string manyZeros;
		for(int i = 0; i < 4; ++i)
			manyZeros += ",\n  {\"kind\": \"zero\", \"length\": " + std::to_string(8u << 20) + "}";
		const std::string tooLong = "{\"device\": \"machinedrum\", \"schema_version\": 1,\n" + sourceJson(stock) + ",\n"
			"\"flash\": [\n"
			"  {\"kind\": \"packed\", \"algorithm\": \"dp\", \"header\": {\"kind\": \"zero\"}, \"plain\": ["
			"{\"kind\": \"owned\", \"base64\": \"" + base64(g_patch) + "\"}]}" + manyZeros + "\n"
			"]}\n";
		check(!md::cfw::applyRecipe(unused, stock.rom, tooLong, error) && unused.empty(),
			"schema 1 uncompressed segments larger than a firmware together are refused");
		std::printf("       (%s)\n", error.c_str());
	}

	void testMonomachineFirmwareState()
	{
		std::vector<uint8_t> patchRam(md::g_patchRamStateSize, 0x5a);
		std::vector<uint8_t> userFlash(md::g_mmUserFlashStateSize, 0xa5);
		std::vector<uint8_t> romA(md::g_romSize, 0xff);
		romA[0x5000] = 1;
		auto romB = romA;
		romB[0x5000] = 2;

		std::vector<uint8_t> state;
		check(md::encodeState(state, patchRam, md::MachineModel::Monomachine, synthLib::StateTypeGlobal, userFlash,
			md::RomLoader::fingerprint(romA)), "custom firmware Monomachine state encodes");
		check(state.size() >= 6 && state[4] == 0 && state[5] == 6, "custom firmware Monomachine state is version 6");
		md::DecodedState decoded;
		check(md::decodeState(decoded, state, romA, md::MachineModel::Monomachine, synthLib::StateTypeGlobal)
			&& decoded.patchRam == patchRam && decoded.userFlash == userFlash,
			"version 6 restores into the firmware that wrote it");
		check(!md::decodeState(decoded, state, romB, md::MachineModel::Monomachine, synthLib::StateTypeGlobal),
			"version 6 does not restore into another firmware");
		check(!md::decodeState(decoded, state, {}, md::MachineModel::Monomachine, synthLib::StateTypeGlobal),
			"version 6 does not restore without a firmware to compare");

		std::vector<uint8_t> official;
		check(md::encodeState(official, patchRam, md::MachineModel::Monomachine, synthLib::StateTypeGlobal, userFlash,
			md::g_mmOs132bFingerprint) && official[5] == 2, "official firmware keeps writing version 2");
		check(!md::decodeState(decoded, official, romA, md::MachineModel::Monomachine, synthLib::StateTypeGlobal),
			"version 2 does not restore into a custom firmware");

		std::vector<uint8_t> patchOnly;
		check(md::encodeState(patchOnly, patchRam, md::MachineModel::Monomachine, synthLib::StateTypeGlobal)
			&& md::decodeState(decoded, patchOnly, romA, md::MachineModel::Monomachine, synthLib::StateTypeGlobal),
			"a storage image (version 1) loads into any firmware");
	}
}

int main()
{
	std::puts("Custom firmware recipe tests\n");
	testNrv2b();
	testLzmaPackets();
	testSchema3();
	testSchema1();
	testMonomachineFirmwareState();
	std::printf("\n%s (%d failures)\n", g_failures == 0 ? "OK" : "FAILED", g_failures);
	return g_failures == 0 ? 0 : 1;
}
