#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "mdLib/mdpanel.h"

namespace mdJucePlugin::computerKeyboard
{
	// Whether the computer keyboard operates the front panel. The standalone app and the plug-ins keep
	// separate switches: in a DAW, keys bound here would be taken from the host's own shortcuts while the
	// plug-in window has keyboard focus, so plug-ins start with it off.
	inline constexpr const char* standaloneConfigKey = "computerKeyboardStandalone";
	inline constexpr const char* pluginConfigKey = "computerKeyboardPlugin";
	inline constexpr bool standaloneDefault = true;
	inline constexpr bool pluginDefault = false;

	constexpr const char* configKey(const bool _standalone)
	{
		return _standalone ? standaloneConfigKey : pluginConfigKey;
	}

	constexpr bool defaultEnabled(const bool _standalone)
	{
		return _standalone ? standaloneDefault : pluginDefault;
	}

	// Nothing is bound until the user learns a key: there is no built-in key map, so no assumption about
	// the keyboard layout. A key is what this computer reports for it, learned by pressing it:
	//   keyCode       JUCE's key code. Letters are kept upper case. On Windows and Linux it is the key's
	//                 unshifted character on the user's own layout, or a JUCE code for keys without one.
	//   nativeKeyCode macOS's virtual key code, which does not change with Shift or Option; -1 elsewhere.
	//   label         what JUCE called the key when it was learned, for display only.
	struct Key
	{
		int keyCode = 0;
		int nativeKeyCode = -1;
		std::string label;

		bool valid() const { return keyCode != 0 || nativeKeyCode >= 0; }
		bool operator==(const Key& _other) const
		{
			return keyCode == _other.keyCode && nativeKeyCode == _other.nativeKeyCode && label == _other.label;
		}
		bool operator!=(const Key& _other) const { return !(*this == _other); }
	};

	constexpr int normaliseKeyCode(const int _keyCode)
	{
		return _keyCode >= 'a' && _keyCode <= 'z' ? _keyCode - 'a' + 'A' : _keyCode;
	}

	// Whether a pressed key is the bound one. Native codes decide where both sides have one, so a Mac key
	// still matches with Shift held; otherwise the JUCE key codes do.
	bool matches(const Key& _bound, int _keyCode, int _nativeKeyCode);

	// What a key can be bound to: any front panel button, or the push switch of a data entry encoder.
	struct Target
	{
		enum class Kind : uint8_t
		{
			None,
			Button,
			Push
		};

		Kind kind = Kind::None;
		md::PanelControl control = md::PanelControl::Trigger1;
		md::PanelEncoder encoder = md::PanelEncoder::DataEntryA;

		static Target button(const md::PanelControl _control) { return { Kind::Button, _control, {} }; }
		static Target push(const md::PanelEncoder _encoder) { return { Kind::Push, {}, _encoder }; }

		bool valid() const { return kind != Kind::None; }
		bool operator==(const Target& _other) const
		{
			if(kind != _other.kind)
				return false;
			switch(kind)
			{
			case Kind::Button: return control == _other.control;
			case Kind::Push: return encoder == _other.encoder;
			default: return true;
			}
		}
		bool operator!=(const Target& _other) const { return !(*this == _other); }
	};

	constexpr size_t g_buttonCount = static_cast<size_t>(md::PanelControl::ClassicExtended) + 1;
	constexpr size_t g_pushCount = static_cast<size_t>(md::PanelEncoder::DataEntryH) + 1;

	bool isAvailable(md::MachineModel _model, const Target& _target);
	std::optional<md::PanelPacket> packetOf(md::MachineModel _model, const Target& _target);

	struct Table
	{
		std::array<Key, g_buttonCount> buttons;	// indexed by md::PanelControl
		std::array<Key, g_pushCount> pushes;	// indexed by md::PanelEncoder

		const Key& operator[](const Target& _target) const;
		Key& operator[](const Target& _target);
		bool operator==(const Table& _other) const { return buttons == _other.buttons && pushes == _other.pushes; }
		bool operator!=(const Table& _other) const { return !(*this == _other); }
	};

	// Plain text, one line per binding, so a map can be read, edited and passed around:
	//   gearmulator-keys 1
	//   platform mac
	//   button Trigger1 49 18 1
	//   push DataEntryA 63236 122 F1
	// Fields: what it binds, the control's name, the key code, the native key code (-1 for none) and the
	// label, which runs to the end of the line. Lines starting with # are comments. A file from another
	// operating system keeps its key codes but not its native codes: letters and digits carry over.
	std::string toText(const Table& _table);

	// Reads a table for the model. Lines that cannot be read, unknown names and controls the model does not
	// have are skipped; each adds a note to _skipped when given. False if the text is not a key map at all.
	bool fromText(const std::string& _text, md::MachineModel _model, Table& _table,
		std::vector<std::string>* _skipped = nullptr);

	const char* platformName();

	// The key map of one machine, with Learn. Owned by the processor so it outlives the editor, and used on
	// the message thread only. Every change is saved straight away to the file given, if any.
	class Map
	{
	public:
		Map(md::MachineModel _model, std::string _filePath);

		md::MachineModel getModel() const { return m_model; }
		const Table& getTable() const { return m_table; }
		uint32_t getRevision() const { return m_revision; }

		// The control a pressed key is bound to.
		std::optional<Target> find(int _keyCode, int _nativeKeyCode) const;

		// Binds a key to a control. A key drives one control, so it leaves any other control it was bound to.
		void bind(const Target& _target, const Key& _key);
		void clear(const Target& _target);
		void clearAll();

		void beginLearn(const Target& _target);
		// Learns the controls one after another; a key learned earlier in the run is ignored, which also
		// keeps the auto-repeat of the last key from binding the next control.
		void beginLearnSequence(const std::vector<Target>& _targets);
		void cancelLearn();
		bool isLearning() const { return m_learn.valid(); }
		bool isLearningSequence() const { return !m_sequence.empty(); }
		const Target& getLearnTarget() const { return m_learn; }
		size_t getSequenceIndex() const { return m_sequenceIndex; }
		size_t getSequenceSize() const { return m_sequence.size(); }

		// Binds the key to the control being learned. False when nothing is being learned or the key is
		// ignored.
		bool learn(const Key& _key);

		// Text for the settings page: the last key the editor saw, and what it did.
		void setLastKey(std::string _text);
		const std::string& getLastKey() const { return m_lastKey; }
		uint32_t getLastKeySerial() const { return m_lastKeySerial; }

	private:
		void load();
		bool save() const;
		void replaceTable(const Table& _table);
		void endSequence();

		const md::MachineModel m_model;
		const std::string m_filePath;
		Table m_table;
		uint32_t m_revision = 0;

		Target m_learn;
		std::vector<Target> m_sequence;
		std::vector<Key> m_sequenceLearned;
		size_t m_sequenceIndex = 0;

		std::string m_lastKey;
		uint32_t m_lastKeySerial = 0;
	};
}
