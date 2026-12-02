#pragma once

#include <memory>
#include <string>
#include <vector>

#include "jucePluginEditorLib/settingsPlugin.h"

#include "mdComputerKeyboard.h"

#include "juce_events/juce_events.h"

namespace Rml
{
	class Element;
}

namespace mdJucePlugin
{
	class Editor;

	// "Trig 1", "Function", "Data entry A push".
	std::string computerKeyTargetLabel(const computerKeyboard::Target& _target);

	// The "Computer Keyboard" settings page: the switch for this wrapper, the last key pressed and what it
	// does, and one row per control of this machine with Learn and Clear. Nothing is bound until learned.
	class SettingsKeyboard : public jucePluginEditorLib::SettingsPlugin,
		private juce::Timer
	{
	public:
		explicit SettingsKeyboard(Editor& _editor);
		~SettingsKeyboard() override;

		std::string getCategoryName() const override { return "Computer Keyboard"; }
		std::string getTemplateName() const override;

		void createUi(Rml::Element* _root) override;

	private:
		using Target = computerKeyboard::Target;

		struct Row
		{
			Target target;
			Rml::Element* key = nullptr;
			Rml::Element* learn = nullptr;
		};

		// "Learn all in order" for one section: learns its rows one after another.
		struct Section
		{
			Rml::Element* button = nullptr;
			std::vector<Target> targets;
		};

		void timerCallback() override;

		void createRows(Rml::Element* _root, const char* _rowId, const std::vector<Target>& _targets);
		void createSection(Rml::Element* _root, const char* _buttonId, const std::vector<Target>& _targets);
		bool isRunning(const Section& _section, const computerKeyboard::Map& _keys) const;
		void refresh();
		void refreshSwitchNote();
		computerKeyboard::Map* keys() const;

		Editor& m_editor;
		std::weak_ptr<void> m_lifetime;
		std::vector<Row> m_rows;
		std::vector<Section> m_sections;
		Rml::Element* m_lastKey = nullptr;
		Rml::Element* m_switchNote = nullptr;

		uint32_t m_revision = ~0u;
		uint32_t m_lastKeySerial = 0;
	};
}
