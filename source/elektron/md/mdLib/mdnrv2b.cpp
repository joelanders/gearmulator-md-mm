#include "mdnrv2b.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace md::nrv2b
{
	namespace
	{
		constexpr uint32_t g_farOffset = 0xd00;	// longer offsets need one more byte of match
		constexpr uint32_t g_endMarkerCode = 0x1000002;

		class BitWriter
		{
		public:
			explicit BitWriter(std::vector<uint8_t>& _out) : m_out(_out) {}

			void bit(const uint32_t _bit)
			{
				if(m_count == 8)
				{
					m_pos = m_out.size();
					m_out.push_back(0);
					m_count = 0;
				}
				if(_bit)
					m_out[m_pos] |= static_cast<uint8_t>(0x80u >> m_count);
				++m_count;
			}

			void byte(const uint8_t _byte) { m_out.push_back(_byte); }

			// Elias-gamma style code the decoder reads as x = 1; do x = 2x + bit; while(!stop)
			void gamma(const uint32_t _value)
			{
				int top = 31;
				while(!(_value >> top))
					--top;
				for(int b = top - 1; b >= 0; --b)
				{
					bit((_value >> b) & 1u);
					bit(b == 0 ? 1u : 0u);
				}
			}

		private:
			std::vector<uint8_t>& m_out;
			size_t m_pos = 0;
			uint32_t m_count = 8;
		};

		uint32_t gammaBits(const uint32_t _value)
		{
			int top = 31;
			while(!(_value >> top))
				--top;
			return 2u * static_cast<uint32_t>(top);
		}

		uint32_t lengthBits(const uint32_t _code)
		{
			return _code >= 4 ? 2u + gammaBits(_code - 2) : 2u;
		}

		uint32_t minLength(const uint32_t _offset)
		{
			return _offset > g_farOffset ? 3u : 2u;
		}

		uint32_t matchBits(const uint32_t _offset, const uint32_t _length, const uint32_t _lastOffset)
		{
			const uint32_t offsetBits = _offset == _lastOffset ? 2u
				: gammaBits(((_offset - 1) >> 8) + 3) + 8u;
			return 1u + offsetBits + lengthBits(_length - 1 - (_offset > g_farOffset ? 1u : 0u));
		}

		struct Token
		{
			uint32_t length;	// 0 = literal
			uint32_t offset;
		};

		void emit(BitWriter& _w, const std::vector<uint8_t>& _plain, const std::vector<Token>& _tokens)
		{
			uint32_t last = 1;
			size_t pos = 0;
			for(const auto& t : _tokens)
			{
				if(!t.length)
				{
					_w.bit(1);
					_w.byte(_plain[pos++]);
					continue;
				}
				_w.bit(0);
				if(t.offset == last)
				{
					_w.gamma(2);
				}
				else
				{
					_w.gamma(((t.offset - 1) >> 8) + 3);
					_w.byte(static_cast<uint8_t>((t.offset - 1) & 0xff));
				}
				const uint32_t code = t.length - 1 - (t.offset > g_farOffset ? 1u : 0u);
				if(code >= 4)
				{
					_w.bit(0);
					_w.bit(0);
					_w.gamma(code - 2);
				}
				else
				{
					_w.bit((code >> 1) & 1u);
					_w.bit(code & 1u);
				}
				last = t.offset;
				pos += t.length;
			}
			_w.bit(0);
			_w.gamma(g_endMarkerCode);
			_w.byte(0xff);
		}

		class MatchFinder
		{
		public:
			struct Match
			{
				uint32_t length;
				uint32_t offset;
			};

			MatchFinder(const std::vector<uint8_t>& _data, const uint32_t _depth, const uint32_t _niceLength)
				: m_data(_data), m_depth(_depth), m_nice(_niceLength)
				, m_head(1u << 16, -1), m_prev(_data.size(), -1), m_last2(1u << 16, -1)
			{
			}

			// The longest match from _b with the bytes at _a, at most _limit long. For one offset, the longest match
			// ends in the same place from every start inside it, so a long run or repeat is scanned once instead of
			// once per position, which made a parse quadratic in its length. The result is the same.
			uint32_t matchLength(const size_t _a, const size_t _b, const size_t _limit) const
			{
				const size_t offset = _b - _a;
				auto& known = m_matchEnds[offset % m_matchEnds.size()];
				if(known.offset != offset || _b < known.start || _b > known.end)
				{
					size_t n = 0;
					const size_t max = m_data.size() - _b;
					while(n < max && m_data[_a + n] == m_data[_b + n])
						++n;
					known = {offset, _b, _b + n};
				}
				return static_cast<uint32_t>(std::min(known.end - _b, _limit));
			}

			// Improving matches at _pos (longer as they get further), then inserts _pos.
			void find(const size_t _pos, std::vector<Match>& _out)
			{
				_out.clear();
				const size_t remain = m_data.size() - _pos;
				uint32_t best = 1;
				if(remain >= 2)
				{
					const uint32_t k2 = (uint32_t(m_data[_pos]) << 8) | m_data[_pos + 1];
					const int64_t j = m_last2[k2];
					if(j >= 0 && _pos - static_cast<size_t>(j) <= g_farOffset)
					{
						const auto len = matchLength(static_cast<size_t>(j), _pos, remain);
						if(len >= 2)
						{
							_out.push_back({len, static_cast<uint32_t>(_pos - static_cast<size_t>(j))});
							best = len;
						}
					}
					m_last2[k2] = static_cast<int64_t>(_pos);
				}
				if(remain >= 3)
				{
					const uint32_t h = hash(_pos);
					int64_t j = m_head[h];
					uint32_t steps = 0;
					while(j >= 0 && steps++ < m_depth && best < m_nice)
					{
						const auto cand = static_cast<size_t>(j);
						if(best >= remain)
							break;
						if(m_data[cand + best] == m_data[_pos + best] || best == 1)
						{
							const auto len = matchLength(cand, _pos, remain);
							const auto off = static_cast<uint32_t>(_pos - cand);
							if(len > best && len >= minLength(off))
							{
								_out.push_back({len, off});
								best = len;
							}
						}
						j = m_prev[cand];
					}
					m_prev[_pos] = m_head[h];
					m_head[h] = static_cast<int64_t>(_pos);
				}
			}

		private:
			uint32_t hash(const size_t _pos) const
			{
				const uint32_t v = (uint32_t(m_data[_pos]) << 16) | (uint32_t(m_data[_pos + 1]) << 8) | m_data[_pos + 2];
				return (v * 2654435761u) >> 16;
			}

			const std::vector<uint8_t>& m_data;
			const uint32_t m_depth;
			const uint32_t m_nice;
			std::vector<int64_t> m_head;
			std::vector<int64_t> m_prev;
			std::vector<int64_t> m_last2;

			// Where the longest match of an offset ends, found from a start at or before it. Offset 0 is never asked.
			struct MatchEnd
			{
				size_t offset = 0;
				size_t start = 0;
				size_t end = 0;
			};
			mutable std::array<MatchEnd, 256> m_matchEnds{};
		};

		// MSVC does not let a local struct's member initializer use a constant of the function.
		constexpr uint64_t g_unreached = std::numeric_limits<uint64_t>::max();
		// The optimal parse tries every match length up to this, and only the longest beyond it.
		constexpr uint32_t g_fullScan = 512;

		std::vector<Token> parseOptimal(const std::vector<uint8_t>& _plain)
		{
			const size_t n = _plain.size();
			constexpr uint64_t inf = g_unreached;
			struct Node
			{
				uint64_t cost = g_unreached;
				uint32_t length = 0;
				uint32_t offset = 0;
				uint32_t last = 1;	// last offset after reaching this position
			};
			std::vector<Node> node(n + 1);
			node[0].cost = 0;

			MatchFinder finder(_plain, 4096, 2048);
			std::vector<MatchFinder::Match> matches;

			// Every length up to g_fullScan, then only the longest, in that order. Stepping through the lengths
			// between them would cost as much as a long match is long.
			const auto forLengths = [](const uint32_t _lo, const uint32_t _hi, const auto& _f)
			{
				for(uint32_t l = _lo; l <= std::min(_hi, g_fullScan); ++l)
					_f(l);
				if(_hi > g_fullScan && _hi >= _lo)
					_f(_hi);
			};

			auto relax = [&](const size_t _from, const uint32_t _len, const uint32_t _off, const uint64_t _cost)
			{
				auto& to = node[_from + _len];
				if(_cost < to.cost)
				{
					to.cost = _cost;
					to.length = _len;
					to.offset = _off;
					to.last = _off ? _off : node[_from].last;
				}
			};

			for(size_t i = 0; i < n; ++i)
			{
				finder.find(i, matches);
				const auto& cur = node[i];
				if(cur.cost == inf)
					continue;
				relax(i, 1, 0, cur.cost + 9);	// literal (offset 0)

				const size_t remain = n - i;
				// repeat offset
				if(cur.last <= i)
				{
					const auto len = finder.matchLength(i - cur.last, i, remain);
					forLengths(minLength(cur.last), len, [&](const uint32_t _l)
					{
						relax(i, _l, cur.last, cur.cost + matchBits(cur.last, _l, cur.last));
					});
				}
				uint32_t prevLen = 1;
				for(const auto& m : matches)
				{
					forLengths(std::max(prevLen + 1, minLength(m.offset)), m.length, [&](const uint32_t _l)
					{
						relax(i, _l, m.offset, cur.cost + matchBits(m.offset, _l, cur.last));
					});
					prevLen = m.length;
				}
			}

			std::vector<Token> tokens;
			for(size_t pos = n; pos > 0;)
			{
				const auto& nd = node[pos];
				if(nd.offset == 0)
				{
					tokens.push_back({0, 0});
					--pos;
				}
				else
				{
					tokens.push_back({nd.length, nd.offset});
					pos -= nd.length;
				}
			}
			std::reverse(tokens.begin(), tokens.end());
			return tokens;
		}

		std::vector<Token> parseGreedy(const std::vector<uint8_t>& _plain)
		{
			std::vector<Token> tokens;
			MatchFinder finder(_plain, 256, 1024);
			std::vector<MatchFinder::Match> matches;
			for(size_t i = 0; i < _plain.size();)
			{
				finder.find(i, matches);
				if(matches.empty())
				{
					tokens.push_back({0, 0});
					++i;
					continue;
				}
				const auto m = matches.back();
				tokens.push_back({m.length, m.offset});
				for(size_t k = 1; k < m.length; ++k)
					finder.find(i + k, matches);
				i += m.length;
			}
			return tokens;
		}
	}

	std::optional<DecodeResult> decode(const std::vector<uint8_t>& _src, size_t _pos, const size_t _maxPlain)
	{
		DecodeResult r;
		uint32_t bb = 0;
		bool overrun = false;
		auto next = [&]() -> uint8_t
		{
			if(_pos >= _src.size())
			{
				overrun = true;
				return 0;
			}
			return _src[_pos++];
		};
		auto getbit = [&]() -> uint32_t
		{
			bb <<= 1;
			if(!(bb & 0xff))
				bb = (uint32_t(next()) << 1) | 1u;
			return (bb >> 8) & 1u;
		};
		uint32_t last = 1;
		for(;;)
		{
			while(getbit())
			{
				r.plain.push_back(next());
				if(overrun || r.plain.size() > _maxPlain)
					return std::nullopt;
			}
			uint32_t off = 1;
			do
			{
				off = off * 2 + getbit();
				if(off > 0x2000000 || overrun)
					return std::nullopt;
			}
			while(!getbit());
			if(off == 2)
			{
				off = last;
			}
			else
			{
				off = (off - 3) * 256 + next();
				if(off == 0xffffffffu)
					break;
				last = ++off;
			}
			uint32_t len = getbit();
			len = len * 2 + getbit();
			if(!len)
			{
				len = 1;
				do
				{
					len = len * 2 + getbit();
					if(len > 0x4000000 || overrun)
						return std::nullopt;
				}
				while(!getbit());
				len += 2;
			}
			len += off > g_farOffset ? 1u : 0u;
			if(overrun || off > r.plain.size() || r.plain.size() + len + 1 > _maxPlain)
				return std::nullopt;
			const size_t start = r.plain.size() - off;
			for(size_t k = 0; k <= len; ++k)
				r.plain.push_back(r.plain[start + k]);
		}
		if(overrun)
			return std::nullopt;
		r.end = _pos;
		return r;
	}

	std::vector<uint8_t> encode(const std::vector<uint8_t>& _plain, const Parse _parse)
	{
		const auto tokens = _parse == Parse::Optimal ? parseOptimal(_plain) : parseGreedy(_plain);
		std::vector<uint8_t> out;
		BitWriter w(out);
		emit(w, _plain, tokens);
		return out;
	}
}
