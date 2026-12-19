#include "mdcfw.h"

#include "mdnrv2b.h"

#include "baseLib/sha256.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <optional>
#include <string_view>
#include <utility>

namespace md::cfw
{
	namespace
	{
		// A recipe's largest single block is the 68k OS (about 430 KB); nothing near these limits is valid.
		constexpr size_t g_maxPlainSize = 8u << 20;
		// All compressed blocks of a recipe together; her largest recipe has 1 MB. Compressing takes about 10 s per MB
		// of data built to be slow, so this bounds how long a malformed recipe keeps the job thread busy.
		constexpr size_t g_maxPlainTotal = 4u << 20;
		constexpr size_t g_maxImageSize = g_osImageRomEnd - g_osImageRomOffset;
		constexpr int g_maxJsonDepth = 32;

		// True if _add more bytes keep _have within _limit. Recipe numbers go up to 2^64 - 1, so no sum may wrap.
		bool fitsWithin(const size_t _have, const uint64_t _add, const size_t _limit)
		{
			return _have <= _limit && _add <= _limit - _have;
		}

		// ------------------------------------------------------------------------------------------------
		// JSON, only as much as a recipe needs. Numbers are kept when they are non-negative integers.

		struct Json
		{
			enum class Type : uint8_t
			{
				Null,
				Bool,
				Number,
				String,
				Array,
				Object
			};

			Type type = Type::Null;
			bool boolean = false;
			bool isUnsigned = false;	// a number that is a non-negative integer below 2^64
			uint64_t number = 0;
			std::string string;
			std::vector<Json> array;
			std::vector<std::pair<std::string, Json>> object;

			const Json* get(const std::string_view _key) const
			{
				if(type != Type::Object)
					return nullptr;
				for(const auto& [key, value] : object)
				{
					if(key == _key)
						return &value;
				}
				return nullptr;
			}
		};

		class JsonReader
		{
		public:
			explicit JsonReader(const std::string& _text) : m_text(_text) {}

			bool read(Json& _out)
			{
				if(!value(_out, 0))
					return false;
				skipSpace();
				return m_pos == m_text.size();
			}

		private:
			void skipSpace()
			{
				while(m_pos < m_text.size() && (m_text[m_pos] == ' ' || m_text[m_pos] == '\t'
					|| m_text[m_pos] == '\n' || m_text[m_pos] == '\r'))
					++m_pos;
			}

			bool literal(const char* _word)
			{
				const auto len = std::strlen(_word);
				if(m_text.compare(m_pos, len, _word) != 0)
					return false;
				m_pos += len;
				return true;
			}

			bool value(Json& _out, const int _depth)
			{
				if(_depth > g_maxJsonDepth)
					return false;
				skipSpace();
				if(m_pos >= m_text.size())
					return false;
				const char c = m_text[m_pos];
				if(c == '{')
					return objectValue(_out, _depth);
				if(c == '[')
					return arrayValue(_out, _depth);
				if(c == '"')
				{
					_out.type = Json::Type::String;
					return stringValue(_out.string);
				}
				if(c == 't' || c == 'f')
				{
					_out.type = Json::Type::Bool;
					_out.boolean = c == 't';
					return literal(c == 't' ? "true" : "false");
				}
				if(c == 'n')
				{
					_out.type = Json::Type::Null;
					return literal("null");
				}
				return numberValue(_out);
			}

			bool objectValue(Json& _out, const int _depth)
			{
				_out.type = Json::Type::Object;
				++m_pos;
				skipSpace();
				if(m_pos < m_text.size() && m_text[m_pos] == '}')
				{
					++m_pos;
					return true;
				}
				for(;;)
				{
					skipSpace();
					std::string key;
					if(m_pos >= m_text.size() || m_text[m_pos] != '"' || !stringValue(key))
						return false;
					skipSpace();
					if(m_pos >= m_text.size() || m_text[m_pos] != ':')
						return false;
					++m_pos;
					Json v;
					if(!value(v, _depth + 1))
						return false;
					_out.object.emplace_back(std::move(key), std::move(v));
					skipSpace();
					if(m_pos >= m_text.size())
						return false;
					if(m_text[m_pos] == ',')
					{
						++m_pos;
						continue;
					}
					if(m_text[m_pos] != '}')
						return false;
					++m_pos;
					return true;
				}
			}

			bool arrayValue(Json& _out, const int _depth)
			{
				_out.type = Json::Type::Array;
				++m_pos;
				skipSpace();
				if(m_pos < m_text.size() && m_text[m_pos] == ']')
				{
					++m_pos;
					return true;
				}
				for(;;)
				{
					Json v;
					if(!value(v, _depth + 1))
						return false;
					_out.array.push_back(std::move(v));
					skipSpace();
					if(m_pos >= m_text.size())
						return false;
					if(m_text[m_pos] == ',')
					{
						++m_pos;
						continue;
					}
					if(m_text[m_pos] != ']')
						return false;
					++m_pos;
					return true;
				}
			}

			static void appendUtf8(std::string& _out, const uint32_t _cp)
			{
				if(_cp < 0x80)
				{
					_out.push_back(static_cast<char>(_cp));
				}
				else if(_cp < 0x800)
				{
					_out.push_back(static_cast<char>(0xc0 | (_cp >> 6)));
					_out.push_back(static_cast<char>(0x80 | (_cp & 0x3f)));
				}
				else if(_cp < 0x10000)
				{
					_out.push_back(static_cast<char>(0xe0 | (_cp >> 12)));
					_out.push_back(static_cast<char>(0x80 | ((_cp >> 6) & 0x3f)));
					_out.push_back(static_cast<char>(0x80 | (_cp & 0x3f)));
				}
				else
				{
					_out.push_back(static_cast<char>(0xf0 | (_cp >> 18)));
					_out.push_back(static_cast<char>(0x80 | ((_cp >> 12) & 0x3f)));
					_out.push_back(static_cast<char>(0x80 | ((_cp >> 6) & 0x3f)));
					_out.push_back(static_cast<char>(0x80 | (_cp & 0x3f)));
				}
			}

			bool hex4(uint32_t& _out)
			{
				if(m_pos + 4 > m_text.size())
					return false;
				_out = 0;
				for(int i = 0; i < 4; ++i)
				{
					const char c = m_text[m_pos++];
					_out <<= 4;
					if(c >= '0' && c <= '9')
						_out |= static_cast<uint32_t>(c - '0');
					else if(c >= 'a' && c <= 'f')
						_out |= static_cast<uint32_t>(c - 'a' + 10);
					else if(c >= 'A' && c <= 'F')
						_out |= static_cast<uint32_t>(c - 'A' + 10);
					else
						return false;
				}
				return true;
			}

			bool stringValue(std::string& _out)
			{
				++m_pos;	// opening quote
				for(;;)
				{
					if(m_pos >= m_text.size())
						return false;
					const auto c = static_cast<unsigned char>(m_text[m_pos++]);
					if(c == '"')
						return true;
					if(c < 0x20)
						return false;
					if(c != '\\')
					{
						_out.push_back(static_cast<char>(c));
						continue;
					}
					if(m_pos >= m_text.size())
						return false;
					const char e = m_text[m_pos++];
					switch(e)
					{
					case '"': _out.push_back('"'); break;
					case '\\': _out.push_back('\\'); break;
					case '/': _out.push_back('/'); break;
					case 'b': _out.push_back('\b'); break;
					case 'f': _out.push_back('\f'); break;
					case 'n': _out.push_back('\n'); break;
					case 'r': _out.push_back('\r'); break;
					case 't': _out.push_back('\t'); break;
					case 'u':
						{
							uint32_t cp;
							if(!hex4(cp))
								return false;
							if(cp >= 0xd800 && cp < 0xdc00 && m_text.compare(m_pos, 2, "\\u") == 0)
							{
								m_pos += 2;
								uint32_t low;
								if(!hex4(low) || low < 0xdc00 || low >= 0xe000)
									return false;
								cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
							}
							appendUtf8(_out, cp);
						}
						break;
					default:
						return false;
					}
				}
			}

			bool numberValue(Json& _out)
			{
				_out.type = Json::Type::Number;
				const auto start = m_pos;
				bool negative = false;
				if(m_text[m_pos] == '-')
				{
					negative = true;
					++m_pos;
				}
				uint64_t v = 0;
				bool overflow = false;
				size_t digits = 0;
				while(m_pos < m_text.size() && std::isdigit(static_cast<unsigned char>(m_text[m_pos])))
				{
					const auto d = static_cast<uint64_t>(m_text[m_pos] - '0');
					if(v > (UINT64_MAX - d) / 10)
						overflow = true;
					else
						v = v * 10 + d;
					++m_pos;
					++digits;
				}
				if(!digits)
					return false;
				bool fraction = false;
				if(m_pos < m_text.size() && m_text[m_pos] == '.')
				{
					fraction = true;
					++m_pos;
					size_t fractionDigits = 0;
					while(m_pos < m_text.size() && std::isdigit(static_cast<unsigned char>(m_text[m_pos])))
					{
						++m_pos;
						++fractionDigits;
					}
					if(!fractionDigits)
						return false;
				}
				if(m_pos < m_text.size() && (m_text[m_pos] == 'e' || m_text[m_pos] == 'E'))
				{
					fraction = true;
					++m_pos;
					if(m_pos < m_text.size() && (m_text[m_pos] == '+' || m_text[m_pos] == '-'))
						++m_pos;
					size_t exponentDigits = 0;
					while(m_pos < m_text.size() && std::isdigit(static_cast<unsigned char>(m_text[m_pos])))
					{
						++m_pos;
						++exponentDigits;
					}
					if(!exponentDigits)
						return false;
				}
				_out.isUnsigned = !negative && !overflow && !fraction;
				_out.number = _out.isUnsigned ? v : 0;
				return m_pos > start;
			}

			const std::string& m_text;
			size_t m_pos = 0;
		};

		// ------------------------------------------------------------------------------------------------

		bool base64Decode(std::vector<uint8_t>& _out, const std::string& _in)
		{
			auto sextet = [](const char _c) -> int
			{
				if(_c >= 'A' && _c <= 'Z')
					return _c - 'A';
				if(_c >= 'a' && _c <= 'z')
					return _c - 'a' + 26;
				if(_c >= '0' && _c <= '9')
					return _c - '0' + 52;
				if(_c == '+')
					return 62;
				if(_c == '/')
					return 63;
				return -1;
			};
			_out.clear();
			if(_in.size() % 4)
				return false;
			_out.reserve(_in.size() / 4 * 3);
			for(size_t i = 0; i < _in.size(); i += 4)
			{
				int v[4];
				int pad = 0;
				for(int k = 0; k < 4; ++k)
				{
					const char c = _in[i + k];
					if(c == '=' && i + 4 == _in.size() && k >= 2)
					{
						v[k] = 0;
						++pad;
						continue;
					}
					if(pad)
						return false;
					v[k] = sextet(c);
					if(v[k] < 0)
						return false;
				}
				const uint32_t triple = (static_cast<uint32_t>(v[0]) << 18) | (static_cast<uint32_t>(v[1]) << 12)
					| (static_cast<uint32_t>(v[2]) << 6) | static_cast<uint32_t>(v[3]);
				_out.push_back(static_cast<uint8_t>(triple >> 16));
				if(pad < 2)
					_out.push_back(static_cast<uint8_t>(triple >> 8));
				if(pad < 1)
					_out.push_back(static_cast<uint8_t>(triple));
			}
			return true;
		}

		std::string lower(std::string _s)
		{
			for(auto& c : _s)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return _s;
		}

		bool sha256Matches(const uint8_t* _data, const size_t _size, const std::string& _expected)
		{
			return baseLib::SHA256(_data, _size).toString() == lower(_expected);
		}

		bool sha256Matches(const std::vector<uint8_t>& _data, const std::string& _expected)
		{
			return sha256Matches(_data.data(), _data.size(), _expected);
		}

		uint32_t readBE32(const std::vector<uint8_t>& _data, const size_t _pos)
		{
			return (static_cast<uint32_t>(_data[_pos]) << 24) | (static_cast<uint32_t>(_data[_pos + 1]) << 16)
				| (static_cast<uint32_t>(_data[_pos + 2]) << 8) | static_cast<uint32_t>(_data[_pos + 3]);
		}

		void writeBE32(std::vector<uint8_t>& _data, const size_t _pos, const uint32_t _value)
		{
			_data[_pos] = static_cast<uint8_t>(_value >> 24);
			_data[_pos + 1] = static_cast<uint8_t>(_value >> 16);
			_data[_pos + 2] = static_cast<uint8_t>(_value >> 8);
			_data[_pos + 3] = static_cast<uint8_t>(_value);
		}

		const std::string* getString(const Json& _object, const std::string_view _key)
		{
			const auto* v = _object.get(_key);
			return v && v->type == Json::Type::String ? &v->string : nullptr;
		}

		bool getUnsigned(uint64_t& _out, const Json& _object, const std::string_view _key)
		{
			const auto* v = _object.get(_key);
			if(!v || v->type != Json::Type::Number || !v->isUnsigned)
				return false;
			_out = v->number;
			return true;
		}

		// ------------------------------------------------------------------------------------------------
		// The official image and the streams a recipe copies from.

		struct Sources
		{
			std::vector<uint8_t> flash;	// the OS update image as it sits at ROM 0x4000
			std::vector<uint8_t> os;	// block 0 of it, decoded: the 68k OS
			std::vector<std::pair<std::string, std::vector<uint8_t>>> streams;	// other decoded blocks

			const std::vector<uint8_t>* stream(const std::string& _id) const
			{
				for(const auto& [id, data] : streams)
				{
					if(id == _id)
						return &data;
				}
				return nullptr;
			}
		};

		bool loadSources(Sources& _src, const Json& _recipe, const std::vector<uint8_t>& _rom, std::string& _error)
		{
			const auto* source = _recipe.get("source");
			uint64_t flashSize = 0;
			uint64_t osSize = 0;
			const std::string* flashSha = source ? getString(*source, "flash_sha256") : nullptr;
			const std::string* osSha = source ? getString(*source, "os_sha256") : nullptr;
			if(!source || !getUnsigned(flashSize, *source, "flash_size") || !flashSha || !osSha
				|| !getUnsigned(osSize, *source, "os_size"))
			{
				_error = "The recipe does not describe its official firmware.";
				return false;
			}
			if(_rom.size() != g_romSize || flashSize == 0 || flashSize > g_maxImageSize
				|| !sha256Matches(_rom.data() + g_osImageRomOffset, flashSize, *flashSha))
			{
				_error = "The official firmware image is not the one this recipe was made for.";
				return false;
			}
			_src.flash.assign(_rom.begin() + g_osImageRomOffset, _rom.begin() + g_osImageRomOffset
				+ static_cast<std::ptrdiff_t>(flashSize));

			auto os = nrv2b::decode(_src.flash, 8, g_maxPlainSize);
			if(!os || os->plain.size() != osSize || !sha256Matches(os->plain, *osSha))
			{
				_error = "The official OS in the firmware image does not decode as the recipe expects.";
				return false;
			}
			_src.os = std::move(os->plain);

			if(const auto* streams = _recipe.get("source_streams"))
			{
				if(streams->type != Json::Type::Array)
				{
					_error = "The recipe's source streams are malformed.";
					return false;
				}
				for(const auto& s : streams->array)
				{
					const auto* id = getString(s, "id");
					const auto* sha = getString(s, "plain_sha256");
					uint64_t offset = 0;
					if(!id || !sha || !getUnsigned(offset, s, "flash_offset")
						|| _src.flash.size() <= 8 || offset >= _src.flash.size() - 8)
					{
						_error = "The recipe's source streams are malformed.";
						return false;
					}
					auto plain = nrv2b::decode(_src.flash, static_cast<size_t>(offset) + 8, g_maxPlainSize);
					if(!plain || !sha256Matches(plain->plain, *sha))
					{
						_error = "Block " + *id + " of the official firmware does not decode as the recipe expects.";
						return false;
					}
					_src.streams.emplace_back(*id, std::move(plain->plain));
				}
			}
			return true;
		}

		// Appends the bytes of one plain operation: owned, copy_os, copy_flash, copy_stream or zero.
		bool appendOp(std::vector<uint8_t>& _out, const Json& _op, const Sources& _src, std::string& _error)
		{
			const auto* kind = getString(_op, "kind");
			if(!kind)
			{
				_error = "A recipe operation has no kind.";
				return false;
			}
			if(*kind == "owned")
			{
				const auto* b64 = getString(_op, "base64");
				std::vector<uint8_t> bytes;
				if(!b64 || !base64Decode(bytes, *b64) || !fitsWithin(_out.size(), bytes.size(), g_maxPlainSize))
				{
					_error = "A recipe operation holds malformed data.";
					return false;
				}
				_out.insert(_out.end(), bytes.begin(), bytes.end());
				return true;
			}
			uint64_t length = 0;
			if(!getUnsigned(length, _op, "length") || !fitsWithin(_out.size(), length, g_maxPlainSize))
			{
				_error = "A recipe operation has an invalid length.";
				return false;
			}
			if(*kind == "zero")
			{
				_out.insert(_out.end(), static_cast<size_t>(length), 0);
				return true;
			}
			const std::vector<uint8_t>* from = nullptr;
			if(*kind == "copy_os")
			{
				from = &_src.os;
			}
			else if(*kind == "copy_flash")
			{
				from = &_src.flash;
			}
			else if(*kind == "copy_stream")
			{
				const auto* id = getString(_op, "stream_id");
				from = id ? _src.stream(*id) : nullptr;
				if(!from)
				{
					_error = "A recipe operation names an unknown source stream.";
					return false;
				}
			}
			else
			{
				_error = "The recipe uses an operation this version does not know: " + *kind + ".";
				return false;
			}
			uint64_t offset = 0;
			if(!getUnsigned(offset, _op, "offset") || offset > from->size() || length > from->size() - offset)
			{
				_error = "A recipe operation copies outside the official firmware.";
				return false;
			}
			_out.insert(_out.end(), from->begin() + static_cast<std::ptrdiff_t>(offset),
				from->begin() + static_cast<std::ptrdiff_t>(offset + length));
			return true;
		}

		// _total counts the plain bytes of all compressed blocks so far, which bounds the work of compressing them.
		bool buildPlain(std::vector<uint8_t>& _out, size_t& _total, const Json& _segment, const Sources& _src,
			std::string& _error)
		{
			const auto* ops = _segment.get("plain");
			if(!ops || ops->type != Json::Type::Array)
			{
				_error = "A compressed recipe segment has no contents.";
				return false;
			}
			_out.clear();
			for(const auto& op : ops->array)
			{
				if(!appendOp(_out, op, _src, _error))
					return false;
			}
			if(!fitsWithin(_total, _out.size(), g_maxPlainTotal))
			{
				_error = "The recipe's compressed blocks hold more than a firmware can.";
				return false;
			}
			_total += _out.size();
			return true;
		}

		// ------------------------------------------------------------------------------------------------
		// LZMA packets for schema 3. The recipe holds the encoder's parse; the range coder below is the
		// one from the LZMA SDK.

		class RangeEncoder
		{
		public:
			explicit RangeEncoder(std::vector<uint8_t>& _out) : m_out(_out) {}

			void bit(uint16_t& _prob, const uint32_t _bit)
			{
				const uint32_t bound = (m_range >> 11) * _prob;
				if(!_bit)
				{
					m_range = bound;
					_prob = static_cast<uint16_t>(_prob + ((2048 - _prob) >> 5));
				}
				else
				{
					m_low += bound;
					m_range -= bound;
					_prob = static_cast<uint16_t>(_prob - (_prob >> 5));
				}
				normalize();
			}

			void direct(const uint32_t _value, int _bits)
			{
				while(_bits-- > 0)
				{
					m_range >>= 1;
					if((_value >> _bits) & 1u)
						m_low += m_range;
					normalize();
				}
			}

			void flush()
			{
				for(int i = 0; i < 5; ++i)
					shiftLow();
			}

		private:
			void normalize()
			{
				while(m_range < (1u << 24))
				{
					m_range <<= 8;
					shiftLow();
				}
			}

			void shiftLow()
			{
				if(static_cast<uint32_t>(m_low) < 0xff000000u || (m_low >> 32) != 0)
				{
					const auto carry = static_cast<uint8_t>(m_low >> 32);
					uint8_t temp = m_cache;
					do
					{
						m_out.push_back(static_cast<uint8_t>(temp + carry));
						temp = 0xff;
					}
					while(--m_cacheSize != 0);
					m_cache = static_cast<uint8_t>(static_cast<uint32_t>(m_low) >> 24);
				}
				++m_cacheSize;
				m_low = static_cast<uint64_t>(static_cast<uint32_t>(m_low) << 8);
			}

			std::vector<uint8_t>& m_out;
			uint64_t m_low = 0;
			uint32_t m_range = 0xffffffffu;
			uint8_t m_cache = 0;
			uint64_t m_cacheSize = 1;
		};

		template<size_t N> void initProbs(std::array<uint16_t, N>& _probs)
		{
			_probs.fill(1024);
		}

		template<size_t N> void bitTree(RangeEncoder& _rc, std::array<uint16_t, N>& _probs, const int _bits,
			const uint32_t _value, const size_t _base = 0)
		{
			uint32_t m = 1;
			for(int i = _bits - 1; i >= 0; --i)
			{
				const uint32_t b = (_value >> i) & 1u;
				_rc.bit(_probs[_base + m], b);
				m = (m << 1) | b;
			}
		}

		template<size_t N> void reverseBitTree(RangeEncoder& _rc, std::array<uint16_t, N>& _probs,
			const int64_t _base, const int _bits, uint32_t _value)
		{
			uint32_t m = 1;
			for(int i = 0; i < _bits; ++i)
			{
				const uint32_t b = _value & 1u;
				_value >>= 1;
				_rc.bit(_probs[static_cast<size_t>(_base + m)], b);
				m = (m << 1) | b;
			}
		}

		constexpr uint32_t g_posStatesMax = 16;
		constexpr uint32_t g_minMatch = 2;
		constexpr uint32_t g_maxMatch = 273;

		struct LengthEncoder
		{
			std::array<uint16_t, 2> choice{};
			std::array<std::array<uint16_t, 8>, g_posStatesMax> low{};
			std::array<std::array<uint16_t, 8>, g_posStatesMax> mid{};
			std::array<uint16_t, 256> high{};

			LengthEncoder()
			{
				initProbs(choice);
				for(auto& p : low)
					initProbs(p);
				for(auto& p : mid)
					initProbs(p);
				initProbs(high);
			}

			void encode(RangeEncoder& _rc, uint32_t _length, const uint32_t _posState)
			{
				_length -= g_minMatch;
				if(_length < 8)
				{
					_rc.bit(choice[0], 0);
					bitTree(_rc, low[_posState], 3, _length);
				}
				else if(_length < 16)
				{
					_rc.bit(choice[0], 1);
					_rc.bit(choice[1], 0);
					bitTree(_rc, mid[_posState], 3, _length - 8);
				}
				else
				{
					_rc.bit(choice[0], 1);
					_rc.bit(choice[1], 1);
					bitTree(_rc, high, 8, _length - 16);
				}
			}
		};

		constexpr std::array<uint8_t, 12> g_literalNext{0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 4, 5};
		constexpr std::array<uint8_t, 12> g_matchNext{7, 7, 7, 7, 7, 7, 7, 10, 10, 10, 10, 10};
		constexpr std::array<uint8_t, 12> g_repNext{8, 8, 8, 8, 8, 8, 8, 11, 11, 11, 11, 11};
		constexpr std::array<uint8_t, 12> g_shortRepNext{9, 9, 9, 9, 9, 9, 9, 11, 11, 11, 11, 11};

		class LzmaEncoder
		{
		public:
			static constexpr uint32_t g_lc = 0;
			static constexpr uint32_t g_lp = 0;
			static constexpr uint32_t g_pb = 1;

			LzmaEncoder(std::vector<uint8_t>& _out, const std::vector<uint8_t>& _plain)
				: m_rc(_out), m_plain(_plain), m_literal(0x300u << (g_lc + g_lp), 1024)
			{
				initProbs(m_isMatch);
				initProbs(m_isRep);
				initProbs(m_isRepG0);
				initProbs(m_isRepG1);
				initProbs(m_isRepG2);
				initProbs(m_isRep0Long);
				for(auto& p : m_slot)
					initProbs(p);
				initProbs(m_special);
				initProbs(m_align);
			}

			bool literals(const uint64_t _count)
			{
				if(_count > m_plain.size() - m_pos)
					return false;
				for(uint64_t i = 0; i < _count; ++i)
					literal();
				return true;
			}

			bool match(const uint64_t _length, const uint64_t _distance)
			{
				if(_length < g_minMatch || _length > g_maxMatch || !matches(_length, _distance))
					return false;
				const uint32_t posState = m_pos & ((1u << g_pb) - 1);
				m_rc.bit(m_isMatch[m_state * g_posStatesMax + posState], 1);
				m_rc.bit(m_isRep[m_state], 0);
				m_matchLength.encode(m_rc, static_cast<uint32_t>(_length), posState);
				const auto d = static_cast<uint32_t>(_distance - 1);
				distance(d, static_cast<uint32_t>(_length));
				m_reps = {d, m_reps[0], m_reps[1], m_reps[2]};
				m_state = g_matchNext[m_state];
				m_pos += static_cast<size_t>(_length);
				return true;
			}

			bool rep(const uint32_t _index, const uint64_t _length)
			{
				if(_index > 3 || _length < 1 || _length > g_maxMatch || (_length == 1 && _index != 0)
					|| !matches(_length, static_cast<uint64_t>(m_reps[_index]) + 1))
					return false;
				const uint32_t posState = m_pos & ((1u << g_pb) - 1);
				m_rc.bit(m_isMatch[m_state * g_posStatesMax + posState], 1);
				m_rc.bit(m_isRep[m_state], 1);
				if(_index == 0)
				{
					m_rc.bit(m_isRepG0[m_state], 0);
					m_rc.bit(m_isRep0Long[m_state * g_posStatesMax + posState], _length == 1 ? 0 : 1);
					if(_length == 1)
					{
						m_state = g_shortRepNext[m_state];
						++m_pos;
						return true;
					}
				}
				else
				{
					m_rc.bit(m_isRepG0[m_state], 1);
					if(_index == 1)
					{
						m_rc.bit(m_isRepG1[m_state], 0);
					}
					else
					{
						m_rc.bit(m_isRepG1[m_state], 1);
						m_rc.bit(m_isRepG2[m_state], _index - 2);
					}
					const auto d = m_reps[_index];
					for(uint32_t i = _index; i > 0; --i)
						m_reps[i] = m_reps[i - 1];
					m_reps[0] = d;
				}
				m_repLength.encode(m_rc, static_cast<uint32_t>(_length), posState);
				m_state = g_repNext[m_state];
				m_pos += static_cast<size_t>(_length);
				return true;
			}

			bool finish()
			{
				if(m_pos != m_plain.size())
					return false;
				const uint32_t posState = m_pos & ((1u << g_pb) - 1);
				m_rc.bit(m_isMatch[m_state * g_posStatesMax + posState], 1);
				m_rc.bit(m_isRep[m_state], 0);
				m_matchLength.encode(m_rc, g_minMatch, posState);
				distance(0xffffffffu, g_minMatch);
				m_rc.flush();
				return true;
			}

		private:
			bool matches(const uint64_t _length, const uint64_t _distance) const
			{
				if(_distance == 0 || _distance > m_pos || _length > m_plain.size() - m_pos)
					return false;
				const auto from = m_pos - static_cast<size_t>(_distance);
				for(size_t i = 0; i < _length; ++i)
				{
					if(m_plain[m_pos + i] != m_plain[from + i])
						return false;
				}
				return true;
			}

			void literal()
			{
				const uint32_t posState = m_pos & ((1u << g_pb) - 1);
				m_rc.bit(m_isMatch[m_state * g_posStatesMax + posState], 0);
				const uint32_t prev = m_pos ? m_plain[m_pos - 1] : 0;
				const size_t base = 0x300u * (((m_pos & ((1u << g_lp) - 1)) << g_lc) + (prev >> (8 - g_lc)));
				uint32_t symbol = m_plain[m_pos] | 0x100u;
				if(m_state < 7)
				{
					while(symbol < 0x10000u)
					{
						m_rc.bit(m_literal[base + (symbol >> 8)], (symbol >> 7) & 1u);
						symbol <<= 1;
					}
				}
				else
				{
					// rep0 + 1 <= the position of the last match, so this stays inside the data
					uint32_t matchByte = m_plain[m_pos - m_reps[0] - 1];
					uint32_t offset = 0x100;
					while(symbol < 0x10000u)
					{
						matchByte <<= 1;
						m_rc.bit(m_literal[base + offset + (matchByte & offset) + (symbol >> 8)], (symbol >> 7) & 1u);
						symbol <<= 1;
						offset &= ~(matchByte ^ symbol);
					}
				}
				m_state = g_literalNext[m_state];
				++m_pos;
			}

			void distance(const uint32_t _distance, const uint32_t _length)
			{
				const uint32_t lenState = std::min<uint32_t>(_length - g_minMatch, 3);
				if(_distance < 4)
				{
					bitTree(m_rc, m_slot[lenState], 6, _distance);
					return;
				}
				uint32_t bits = 0;
				while((_distance >> bits) > 1)
					++bits;
				const uint32_t slot = (bits << 1) | ((_distance >> (bits - 1)) & 1u);
				bitTree(m_rc, m_slot[lenState], 6, slot);
				const int footerBits = static_cast<int>(slot >> 1) - 1;
				const uint64_t base = static_cast<uint64_t>(2u | (slot & 1u)) << footerBits;
				const auto reduced = static_cast<uint32_t>(_distance - base);
				if(slot < 14)
				{
					reverseBitTree(m_rc, m_special, static_cast<int64_t>(base) - slot - 1, footerBits, reduced);
				}
				else
				{
					m_rc.direct(reduced >> 4, footerBits - 4);
					reverseBitTree(m_rc, m_align, 0, 4, reduced & 15u);
				}
			}

			RangeEncoder m_rc;
			const std::vector<uint8_t>& m_plain;
			size_t m_pos = 0;
			uint32_t m_state = 0;
			std::array<uint32_t, 4> m_reps{};

			std::array<uint16_t, 12 * g_posStatesMax> m_isMatch{};
			std::array<uint16_t, 12> m_isRep{};
			std::array<uint16_t, 12> m_isRepG0{};
			std::array<uint16_t, 12> m_isRepG1{};
			std::array<uint16_t, 12> m_isRepG2{};
			std::array<uint16_t, 12 * g_posStatesMax> m_isRep0Long{};
			std::vector<uint16_t> m_literal;
			std::array<std::array<uint16_t, 64>, 4> m_slot{};
			std::array<uint16_t, 115> m_special{};
			std::array<uint16_t, 16> m_align{};
			LengthEncoder m_matchLength;
			LengthEncoder m_repLength;
		};

		bool readVarint(uint64_t& _out, const std::vector<uint8_t>& _in, size_t& _pos)
		{
			_out = 0;
			for(int shift = 0; shift < 63; shift += 7)
			{
				if(_pos >= _in.size())
					return false;
				const uint8_t b = _in[_pos++];
				_out |= static_cast<uint64_t>(b & 0x7f) << shift;
				if(!(b & 0x80))
					return true;
			}
			return false;
		}

		// ------------------------------------------------------------------------------------------------

		bool buildSchema3(std::vector<uint8_t>& _image, const Json& _segments, const Sources& _src,
			std::string& _error)
		{
			std::vector<uint8_t> plain;
			size_t plainTotal = 0;
			std::vector<uint8_t> decisions;
			for(const auto& segment : _segments.array)
			{
				const auto* kind = getString(segment, "kind");
				if(!kind || *kind != "lzma")
				{
					if(!appendOp(_image, segment, _src, _error))
						return false;
				}
				else
				{
					const auto* d = getString(segment, "decisions");
					if(!d || !base64Decode(decisions, *d))
					{
						_error = "A compressed recipe segment holds malformed data.";
						return false;
					}
					if(!buildPlain(plain, plainTotal, segment, _src, _error)
						|| !encodeLzmaPackets(_image, plain, decisions, _error))
						return false;
				}
				if(_image.size() > g_maxImageSize)
				{
					_error = "The patched firmware would not fit in the machine's flash.";
					return false;
				}
			}
			return true;
		}

		bool buildSchema1(std::vector<uint8_t>& _image, const Json& _segments, const Sources& _src,
			std::string& _error)
		{
			const auto& segs = _segments.array;
			const size_t n = segs.size();
			std::vector<bool> packed(n, false);
			std::vector<std::vector<uint8_t>> fixed(n);	// the bytes of every segment that is not compressed
			std::vector<std::optional<uint64_t>> anchor(n);	// where her layout puts a segment

			size_t fixedTotal = 0;
			for(size_t i = 0; i < n; ++i)
			{
				const auto* kind = getString(segs[i], "kind");
				if(kind && *kind == "packed")
				{
					packed[i] = true;
					continue;
				}
				if(!appendOp(fixed[i], segs[i], _src, _error))
					return false;
				// All of them go into the image, so together they fit it.
				if(!fitsWithin(fixedTotal, fixed[i].size(), g_maxImageSize))
				{
					_error = "The patched firmware would not fit in the machine's flash.";
					return false;
				}
				fixedTotal += fixed[i].size();
				// Uncompressed copies of the official image keep their offsets.
				uint64_t offset = 0;
				if(kind && *kind == "copy_flash" && getUnsigned(offset, segs[i], "offset"))
					anchor[i] = offset;
			}

			auto headerKind = [&](const size_t _i) -> const std::string*
			{
				const auto* header = segs[_i].get("header");
				return header ? getString(*header, "kind") : nullptr;
			};

			// The Machinedrum layout lists every later block without a header in a table of (flash address,
			// RAM address) pairs, stored as raw bytes after the first such block. Its first byte sits in the
			// zero run before it.
			std::vector<size_t> zeroHeader;
			for(size_t i = 0; i < n; ++i)
			{
				const auto* hk = packed[i] ? headerKind(i) : nullptr;
				if(hk && *hk == "zero")
					zeroHeader.push_back(i);
			}
			if(zeroHeader.size() > 2)
			{
				std::vector<uint8_t> raw{0};
				for(size_t j = zeroHeader.front() + 2; j < n && !packed[j]; ++j)
					raw.insert(raw.end(), fixed[j].begin(), fixed[j].end());
				std::vector<uint32_t> addresses;
				for(size_t k = 0; k + 8 <= raw.size(); k += 8)
				{
					const auto address = readBE32(raw, k);
					if(address)
						addresses.push_back(address);
				}
				if(addresses.size() != zeroHeader.size() - 1)
				{
					_error = "The recipe's block table does not match its blocks.";
					return false;
				}
				for(size_t k = 0; k < addresses.size(); ++k)
				{
					if(addresses[k] < g_osImageRomOffset)
					{
						_error = "The recipe's block table does not match its blocks.";
						return false;
					}
					anchor[zeroHeader[k + 1]] = addresses[k] - g_osImageRomOffset;
				}
			}

			// A fixed-size segment right before an anchored one is anchored too.
			for(size_t i = n; i-- > 1;)
			{
				const auto prev = i - 1;
				if(!anchor[prev] && !packed[prev] && anchor[i])
				{
					if(*anchor[i] < fixed[prev].size())
					{
						_error = "The recipe's layout is inconsistent.";
						return false;
					}
					anchor[prev] = *anchor[i] - fixed[prev].size();
				}
			}

			struct Header
			{
				size_t pos;
				uint32_t size;
			};
			std::vector<Header> headers;
			std::vector<uint8_t> plain;
			size_t plainTotal = 0;
			// The OS finds each block from the one before: the next header follows this one's data after the
			// size in its header. A block with an official header keeps the official size, and the zero run
			// after it pads her block to that size. Ours has another length, so the slot end is what counts.
			std::optional<uint64_t> slotEnd;
			auto isZeroRun = [&](const size_t _i)
			{
				const auto* kind = getString(segs[_i], "kind");
				return !packed[_i] && kind && *kind == "zero";
			};
			for(size_t i = 0; i < n; ++i)
			{
				if(slotEnd)
				{
					if(isZeroRun(i))
						continue;
					if(anchor[i] && *anchor[i] != *slotEnd)
					{
						_error = "The recipe's layout is inconsistent.";
						return false;
					}
					anchor[i] = *slotEnd;
					slotEnd.reset();
				}
				if(anchor[i])
				{
					if(*anchor[i] > g_maxImageSize)
					{
						_error = "The patched firmware would not fit in the machine's flash.";
						return false;
					}
					if(_image.size() > *anchor[i])
					{
						_error = "Segment " + std::to_string(i) + " of the recipe does not fit the space its layout gives it.";
						return false;
					}
					_image.resize(static_cast<size_t>(*anchor[i]), 0);
				}
				if(!packed[i])
				{
					_image.insert(_image.end(), fixed[i].begin(), fixed[i].end());
					continue;
				}

				if(!buildPlain(plain, plainTotal, segs[i], _src, _error))
					return false;
				const auto compressed = nrv2b::encode(plain);
				const auto check = nrv2b::decode(compressed, 0, plain.size() + 1);
				if(!check || check->plain != plain || check->end != compressed.size())
				{
					_error = "A compressed block failed to decode back to its contents.";
					return false;
				}

				const auto* hk = headerKind(i);
				if(!hk || (*hk != "stock_flash" && *hk != "zero"))
				{
					_error = "The recipe uses a block header this version does not know.";
					return false;
				}
				if(*hk == "stock_flash")
				{
					// The size comes from the official block in the same place; the boot loader checksums that
					// many bytes. Her layout gives the new block exactly that space.
					const auto* header = segs[i].get("header");
					uint64_t offset = 0;
					if(!getUnsigned(offset, *header, "offset")
						|| _src.flash.size() < 8 || offset > _src.flash.size() - 8)
					{
						_error = "A recipe block header points outside the official firmware.";
						return false;
					}
					const auto size = readBE32(_src.flash, static_cast<size_t>(offset));
					if(compressed.size() > size)
					{
						_error = "Block " + std::to_string(i) + " of the recipe does not fit its official slot.";
						return false;
					}
					headers.push_back({_image.size(), size});
					if(i + 1 < n && isZeroRun(i + 1))
						slotEnd = _image.size() + 8 + size;
				}
				_image.insert(_image.end(), 8, 0);
				_image.insert(_image.end(), compressed.begin(), compressed.end());
				if(_image.size() > g_maxImageSize)
				{
					_error = "The patched firmware would not fit in the machine's flash.";
					return false;
				}
			}
			if(slotEnd)
			{
				if(*slotEnd > g_maxImageSize)
				{
					_error = "The patched firmware would not fit in the machine's flash.";
					return false;
				}
				_image.resize(static_cast<size_t>(*slotEnd), 0);
			}

			for(const auto& h : headers)
			{
				if(h.size > _image.size() - h.pos - 8)
				{
					_error = "A block header covers more than the patched firmware holds.";
					return false;
				}
				uint32_t sum = 0;
				for(size_t k = 0; k < h.size; ++k)
					sum += _image[h.pos + 8 + k];
				writeBE32(_image, h.pos, h.size);
				writeBE32(_image, h.pos + 4, sum);
			}
			if(_image.size() & 1)
				_image.push_back(0);
			return true;
		}

		bool parseRecipe(Json& _recipe, RecipeInfo& _info, const std::string& _json, std::string& _error)
		{
			if(!JsonReader(_json).read(_recipe) || _recipe.type != Json::Type::Object)
			{
				_error = "The recipe is not valid JSON.";
				return false;
			}
			const auto* device = getString(_recipe, "device");
			uint64_t schema = 0;
			if(!device || !getUnsigned(schema, _recipe, "schema_version"))
			{
				_error = "The file is not a firmware recipe.";
				return false;
			}
			if(*device == "machinedrum")
				_info.model = MachineModel::Machinedrum;
			else if(*device == "monomachine")
				_info.model = MachineModel::Monomachine;
			else
			{
				_error = "The recipe is for a device this version does not know: " + *device + ".";
				return false;
			}
			_info.schemaVersion = static_cast<uint32_t>(std::min<uint64_t>(schema, UINT32_MAX));

			const auto* source = _recipe.get("source");
			const auto* output = _recipe.get("output");
			uint64_t value = 0;
			if(source)
			{
				if(const auto* s = getString(*source, "flash_sha256"))
					_info.sourceFlashSha256 = *s;
				if(getUnsigned(value, *source, "flash_size"))
					_info.sourceFlashSize = static_cast<uint32_t>(std::min<uint64_t>(value, UINT32_MAX));
			}
			if(output)
			{
				if(const auto* s = getString(*output, "flash_sha256"))
					_info.outputFlashSha256 = *s;
				if(getUnsigned(value, *output, "flash_size"))
					_info.outputFlashSize = static_cast<uint32_t>(std::min<uint64_t>(value, UINT32_MAX));
				if(const auto* s = getString(*output, "filename"))
				{
					_info.name = *s;
					if(_info.name.size() > 4 && lower(_info.name.substr(_info.name.size() - 4)) == ".syx")
						_info.name.resize(_info.name.size() - 4);
				}
			}
			return true;
		}
	}

	bool encodeLzmaPackets(std::vector<uint8_t>& _out, const std::vector<uint8_t>& _plain,
		const std::vector<uint8_t>& _decisions, std::string& _error)
	{
		std::vector<uint8_t> out;
		LzmaEncoder enc(out, _plain);
		size_t pos = 0;
		while(pos < _decisions.size())
		{
			uint64_t v = 0;
			bool ok = readVarint(v, _decisions, pos);
			if(ok)
			{
				switch(v & 3)
				{
				case 0:
					ok = enc.literals((v >> 2) + 1);
					break;
				case 1:
					{
						uint64_t distance = 0;
						ok = readVarint(distance, _decisions, pos) && distance < UINT32_MAX
							&& enc.match((v >> 2) + 2, distance + 1);
					}
					break;
				case 2:
					ok = enc.rep(static_cast<uint32_t>((v >> 2) & 3), (v >> 4) + 1);
					break;
				default:
					ok = false;
					break;
				}
			}
			if(!ok)
			{
				_error = "A compressed recipe segment does not match its contents.";
				return false;
			}
		}
		if(!enc.finish())
		{
			_error = "A compressed recipe segment does not cover its contents.";
			return false;
		}
		_out.insert(_out.end(), out.begin(), out.end());
		return true;
	}

	bool readRecipeInfo(RecipeInfo& _info, const std::string& _recipeJson, std::string& _error)
	{
		Json recipe;
		RecipeInfo info;
		if(!parseRecipe(recipe, info, _recipeJson, _error))
			return false;
		_info = std::move(info);
		return true;
	}

	bool applyRecipe(std::vector<uint8_t>& _out, const std::vector<uint8_t>& _stockRom,
		const std::string& _recipeJson, std::string& _error)
	{
		Json recipe;
		RecipeInfo info;
		if(!parseRecipe(recipe, info, _recipeJson, _error))
			return false;
		if(info.schemaVersion != 1 && info.schemaVersion != 3)
		{
			_error = "The recipe uses format " + std::to_string(info.schemaVersion)
				+ ", which this version cannot build. A newer version of the plug-in may.";
			return false;
		}

		Sources src;
		if(!loadSources(src, recipe, _stockRom, _error))
			return false;

		const auto* segments = recipe.get("flash");
		if(!segments || segments->type != Json::Type::Array || segments->array.empty())
		{
			_error = "The recipe has no firmware contents.";
			return false;
		}

		std::vector<uint8_t> image;
		image.reserve(g_maxImageSize);
		const bool built = info.schemaVersion == 1
			? buildSchema1(image, *segments, src, _error)
			: buildSchema3(image, *segments, src, _error);
		if(!built)
			return false;

		if(info.schemaVersion == 3 && (image.size() != info.outputFlashSize
			|| !sha256Matches(image, info.outputFlashSha256)))
		{
			_error = "The patched firmware does not match the recipe's checksum.";
			return false;
		}
		if(image.size() > g_maxImageSize)
		{
			_error = "The patched firmware would not fit in the machine's flash.";
			return false;
		}

		// The update only writes where the official image ends in erased flash.
		const size_t oldEnd = g_osImageRomOffset + src.flash.size();
		const size_t newEnd = g_osImageRomOffset + image.size();
		for(size_t a = oldEnd; a < newEnd; ++a)
		{
			if(_stockRom[a] != 0xff)
			{
				_error = "The firmware image holds data where the patched firmware would go.";
				return false;
			}
		}

		std::vector<uint8_t> out(_stockRom);
		std::fill(out.begin() + g_osImageRomOffset, out.begin() + static_cast<std::ptrdiff_t>(std::max(oldEnd, newEnd)),
			static_cast<uint8_t>(0xff));
		std::copy(image.begin(), image.end(), out.begin() + g_osImageRomOffset);
		_out = std::move(out);
		return true;
	}
}
