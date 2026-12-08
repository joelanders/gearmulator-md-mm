#include "mdComputerKeyboard.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "baseLib/filesystem.h"

namespace mdJucePlugin::computerKeyboard
{
	namespace
	{
		constexpr const char* g_textHeader = "gearmulator-keys";
		constexpr int g_textVersion = 1;

		std::optional<size_t> controlFromName(const std::string& _name)
		{
			for(size_t i = 0; i < g_buttonCount; ++i)
				if(_name == md::panelControlName(static_cast<md::PanelControl>(i)))
					return i;
			return {};
		}

		std::optional<size_t> encoderFromName(const std::string& _name)
		{
			for(size_t i = 0; i < g_pushCount; ++i)
				if(_name == md::panelEncoderName(static_cast<md::PanelEncoder>(i)))
					return i;
			return {};
		}

		std::optional<int> parseInt(const std::string& _text)
		{
			if(_text.empty())
				return {};
			try
			{
				size_t used = 0;
				const auto value = std::stoi(_text, &used, 10);
				if(used != _text.size())
					return {};
				return value;
			}
			catch(...)
			{
				return {};
			}
		}

		std::string trim(const std::string& _text)
		{
			const auto first = _text.find_first_not_of(" \t\r\n");
			if(first == std::string::npos)
				return {};
			const auto last = _text.find_last_not_of(" \t\r\n");
			return _text.substr(first, last - first + 1);
		}
	}

	bool matches(const Key& _bound, const int _keyCode, const int _nativeKeyCode)
	{
		if(!_bound.valid())
			return false;
		if(_bound.nativeKeyCode >= 0 && _nativeKeyCode >= 0)
			return _bound.nativeKeyCode == _nativeKeyCode;
		return _bound.keyCode != 0 && _bound.keyCode == normaliseKeyCode(_keyCode);
	}

	std::optional<md::PanelPacket> packetOf(const md::MachineModel _model, const Target& _target)
	{
		switch(_target.kind)
		{
		case Target::Kind::Button: return md::panelPacket(_model, _target.control);
		case Target::Kind::Push: return md::panelEncoderPressPacket(_model, _target.encoder);
		default: return {};
		}
	}

	bool isAvailable(const md::MachineModel _model, const Target& _target)
	{
		return packetOf(_model, _target).has_value();
	}

	const Key& Table::operator[](const Target& _target) const
	{
		return _target.kind == Target::Kind::Push ? pushes[static_cast<size_t>(_target.encoder)]
			: buttons[static_cast<size_t>(_target.control)];
	}

	Key& Table::operator[](const Target& _target)
	{
		return _target.kind == Target::Kind::Push ? pushes[static_cast<size_t>(_target.encoder)]
			: buttons[static_cast<size_t>(_target.control)];
	}

	const char* platformName()
	{
#if defined(__APPLE__)
		return "mac";
#elif defined(_WIN32)
		return "windows";
#else
		return "linux";
#endif
	}

	std::string toText(const Table& _table)
	{
		std::ostringstream out;
		out << g_textHeader << ' ' << g_textVersion << '\n';
		out << "platform " << platformName() << '\n';

		const auto line = [&out](const char* _kind, const char* _name, const Key& _key)
		{
			if(!_key.valid())
				return;
			out << _kind << ' ' << _name << ' ' << _key.keyCode << ' ' << _key.nativeKeyCode;
			if(!_key.label.empty())
				out << ' ' << _key.label;
			out << '\n';
		};

		for(size_t i = 0; i < g_buttonCount; ++i)
			line("button", md::panelControlName(static_cast<md::PanelControl>(i)), _table.buttons[i]);
		for(size_t i = 0; i < g_pushCount; ++i)
			line("push", md::panelEncoderName(static_cast<md::PanelEncoder>(i)), _table.pushes[i]);
		return out.str();
	}

	bool fromText(const std::string& _text, const md::MachineModel _model, Table& _table,
		std::vector<std::string>* const _skipped)
	{
		std::istringstream in(_text);
		std::string line;

		const auto skip = [_skipped](const size_t _lineNumber, const std::string& _why)
		{
			if(_skipped)
				_skipped->push_back("line " + std::to_string(_lineNumber) + ": " + _why);
		};

		// The header may follow blank lines and comments, so a map pasted with a note above it still reads.
		size_t lineNumber = 0;
		bool header = false;
		while(std::getline(in, line))
		{
			++lineNumber;
			const auto text = trim(line);
			if(text.empty() || text[0] == '#')
				continue;
			std::istringstream words(text);
			std::string name;
			int version = 0;
			header = (words >> name >> version) && name == g_textHeader && version >= 1 && version <= g_textVersion;
			break;
		}
		if(!header)
			return false;

		Table table;
		bool samePlatform = true;

		while(std::getline(in, line))
		{
			++lineNumber;
			const auto text = trim(line);
			if(text.empty() || text[0] == '#')
				continue;

			std::istringstream words(text);
			std::string kind;
			words >> kind;

			if(kind == "platform")
			{
				std::string platform;
				words >> platform;
				samePlatform = platform == platformName();
				continue;
			}

			std::string name, keyText, nativeText;
			if(!(words >> name >> keyText >> nativeText))
			{
				skip(lineNumber, "expected a control name, a key code and a native key code");
				continue;
			}
			const auto keyCode = parseInt(keyText);
			const auto nativeKeyCode = parseInt(nativeText);
			if(!keyCode || !nativeKeyCode)
			{
				skip(lineNumber, "the key codes are not numbers");
				continue;
			}

			std::string label;
			std::getline(words, label);
			Key key{ normaliseKeyCode(*keyCode), samePlatform ? std::max(-1, *nativeKeyCode) : -1, trim(label) };
			if(!key.valid())
			{
				skip(lineNumber, "no key");
				continue;
			}

			Target target;
			if(kind == "button")
			{
				if(const auto index = controlFromName(name))
					target = Target::button(static_cast<md::PanelControl>(*index));
			}
			else if(kind == "push")
			{
				if(const auto index = encoderFromName(name))
					target = Target::push(static_cast<md::PanelEncoder>(*index));
			}
			else
			{
				skip(lineNumber, "unknown kind '" + kind + "'");
				continue;
			}

			if(!target.valid())
			{
				skip(lineNumber, "unknown control '" + name + "'");
				continue;
			}
			if(!isAvailable(_model, target))
			{
				skip(lineNumber, "this machine has no " + name);
				continue;
			}

			// A key drives one control: a later line wins.
			for(auto& bound : table.buttons)
				if(bound.valid() && matches(bound, key.keyCode, key.nativeKeyCode))
				{
					skip(lineNumber, "the key was also bound earlier in the file; this line wins");
					bound = {};
				}
			for(auto& bound : table.pushes)
				if(bound.valid() && matches(bound, key.keyCode, key.nativeKeyCode))
				{
					skip(lineNumber, "the key was also bound earlier in the file; this line wins");
					bound = {};
				}
			table[target] = key;
		}

		_table = table;
		return true;
	}

	Map::Map(const md::MachineModel _model, std::string _filePath)
		: m_model(_model)
		, m_filePath(std::move(_filePath))
	{
		load();
	}

	std::optional<Target> Map::find(const int _keyCode, const int _nativeKeyCode) const
	{
		for(size_t i = 0; i < g_buttonCount; ++i)
			if(matches(m_table.buttons[i], _keyCode, _nativeKeyCode))
				return Target::button(static_cast<md::PanelControl>(i));
		for(size_t i = 0; i < g_pushCount; ++i)
			if(matches(m_table.pushes[i], _keyCode, _nativeKeyCode))
				return Target::push(static_cast<md::PanelEncoder>(i));
		return {};
	}

	void Map::bind(const Target& _target, const Key& _key)
	{
		if(!isAvailable(m_model, _target) || !_key.valid())
			return;
		auto table = m_table;
		for(auto& bound : table.buttons)
			if(matches(bound, _key.keyCode, _key.nativeKeyCode))
				bound = {};
		for(auto& bound : table.pushes)
			if(matches(bound, _key.keyCode, _key.nativeKeyCode))
				bound = {};
		table[_target] = _key;
		replaceTable(table);
	}

	void Map::clear(const Target& _target)
	{
		if(!_target.valid() || !m_table[_target].valid())
			return;
		auto table = m_table;
		table[_target] = {};
		replaceTable(table);
	}

	void Map::clearAll()
	{
		endSequence();
		replaceTable({});
	}

	void Map::beginLearn(const Target& _target)
	{
		endSequence();
		if(isAvailable(m_model, _target))
			m_learn = _target;
		++m_revision;
	}

	void Map::beginLearnSequence(const std::vector<Target>& _targets)
	{
		endSequence();
		for(const auto& target : _targets)
			if(isAvailable(m_model, target))
				m_sequence.push_back(target);
		if(!m_sequence.empty())
			m_learn = m_sequence.front();
		++m_revision;
	}

	void Map::cancelLearn()
	{
		if(!isLearning())
			return;
		endSequence();
		++m_revision;
	}

	void Map::endSequence()
	{
		m_sequence.clear();
		m_sequenceLearned.clear();
		m_sequenceIndex = 0;
		m_learn = {};
	}

	bool Map::learn(const Key& _key)
	{
		if(!isLearning() || !_key.valid())
			return false;

		for(const auto& learned : m_sequenceLearned)
			if(matches(learned, _key.keyCode, _key.nativeKeyCode))
				return false;

		const auto target = m_learn;
		if(m_sequence.empty())
		{
			m_learn = {};
		}
		else
		{
			m_sequenceLearned.push_back(_key);
			if(++m_sequenceIndex < m_sequence.size())
				m_learn = m_sequence[m_sequenceIndex];
			else
				endSequence();
		}

		bind(target, _key);
		return true;
	}

	void Map::setLastKey(std::string _text)
	{
		m_lastKey = std::move(_text);
		++m_lastKeySerial;
	}

	void Map::load()
	{
		if(m_filePath.empty())
			return;

		std::ifstream file(m_filePath, std::ios::binary);
		if(!file)
			return;

		std::stringstream text;
		text << file.rdbuf();

		Table table;
		if(fromText(text.str(), m_model, table))
			m_table = table;
	}

	bool Map::save() const
	{
		if(m_filePath.empty())
			return false;

		// getPath returns the whole name when there is no folder part.
		if(m_filePath.find_last_of("/\\") != std::string::npos)
			baseLib::filesystem::createDirectory(baseLib::filesystem::getPath(m_filePath));

		std::ofstream file(m_filePath, std::ios::binary | std::ios::trunc);
		if(!file)
			return false;
		file << toText(m_table);
		return static_cast<bool>(file);
	}

	void Map::replaceTable(const Table& _table)
	{
		m_table = _table;
		save();
		++m_revision;
	}
}
