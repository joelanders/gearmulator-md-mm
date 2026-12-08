#include "mdSettingsKeyboard.h"

#include "mdEditor.h"
#include "mdSettingsPanelMidi.h"

#include "jucePluginEditorLib/pluginProcessor.h"

#include "juceRmlUi/rmlEventListener.h"
#include "juceRmlUi/rmlHelper.h"

#include "RmlUi/Core/Element.h"
#include "RmlUi/Core/ID.h"
#include "RmlUi/Core/StringUtilities.h"

namespace mdJucePlugin
{
	std::string computerKeyTargetLabel(const computerKeyboard::Target& _target)
	{
		switch(_target.kind)
		{
		case computerKeyboard::Target::Kind::Button: return panelControlLabel(_target.control);
		case computerKeyboard::Target::Kind::Push: return panelEncoderLabel(_target.encoder) + " push";
		default: return {};
		}
	}

	SettingsKeyboard::SettingsKeyboard(Editor& _editor)
		: SettingsPlugin(_editor.getProcessor())
		, m_editor(_editor)
		, m_lifetime(_editor.getLifetimeToken())
	{
	}

	SettingsKeyboard::~SettingsKeyboard()
	{
		stopTimer();
		// Leaving the page must not leave the keyboard waiting for a key to learn.
		if(auto* const k = keys())
			k->cancelLearn();
	}

	std::string SettingsKeyboard::getTemplateName() const
	{
		return "tus_settings_keyboard_" + m_editor.getSettingsTemplateSuffix();
	}

	computerKeyboard::Map* SettingsKeyboard::keys() const
	{
		return m_lifetime.expired() ? nullptr : &m_editor.getComputerKeyboard();
	}

	void SettingsKeyboard::createUi(Rml::Element* _root)
	{
		const auto model = m_editor.getComputerKeyboard().getModel();

		// One row per control this machine actually has.
		std::vector<Target> trigs;
		std::vector<Target> buttons;
		for(size_t i = 0; i < computerKeyboard::g_buttonCount; ++i)
		{
			const auto target = Target::button(static_cast<md::PanelControl>(i));
			if(!computerKeyboard::isAvailable(model, target))
				continue;
			const bool trig = target.control >= md::PanelControl::Trigger1 && target.control <= md::PanelControl::Trigger16;
			(trig ? trigs : buttons).push_back(target);
		}

		std::vector<Target> pushes;
		for(size_t i = 0; i < computerKeyboard::g_pushCount; ++i)
		{
			const auto target = Target::push(static_cast<md::PanelEncoder>(i));
			if(computerKeyboard::isAvailable(model, target))
				pushes.push_back(target);
		}

		createRows(_root, "trigRow", trigs);
		createRows(_root, "buttonRow", buttons);
		createRows(_root, "pushRow", pushes);

		createSection(_root, "btLearnAllTrigs", trigs);
		createSection(_root, "btLearnAllButtons", buttons);
		createSection(_root, "btLearnAllPushes", pushes);

		m_lastKey = juceRmlUi::helper::findChild(_root, "computerKeyboardLastKey", false);
		m_switchNote = juceRmlUi::helper::findChild(_root, "computerKeyboardSwitchNote", false);

		const auto standalone = m_editor.isStandalone();
		if(auto* const label = juceRmlUi::helper::findChild(_root, "computerKeyboardSwitchLabel", false))
			label->SetInnerRML(standalone ? "Use the computer keyboard in the standalone app"
				: "Use the computer keyboard in plug-ins");
		createToggleButton(_root, "btComputerKeyboard", m_editor.getProcessor().getConfig(),
			computerKeyboard::configKey(standalone), [this](bool)
			{
				m_editor.applyComputerKeyboard();
				refreshSwitchNote();
			}, computerKeyboard::defaultEnabled(standalone));

		if(auto* const clearAll = juceRmlUi::helper::findChild(_root, "btComputerKeyboardClearAll", false))
		{
			juceRmlUi::EventListener::Add(clearAll, Rml::EventId::Click, [this](Rml::Event& _event)
			{
				_event.StopPropagation();
				if(auto* const k = keys())
					k->clearAll();
			});
		}

		refreshSwitchNote();
		refresh();
		startTimerHz(20);	// redraws when the map's revision or the last key changes
	}

	bool SettingsKeyboard::isRunning(const Section& _section, const computerKeyboard::Map& _keys) const
	{
		if(!_keys.isLearningSequence())
			return false;
		for(const auto& target : _section.targets)
			if(target == _keys.getLearnTarget())
				return true;
		return false;
	}

	void SettingsKeyboard::createSection(Rml::Element* const _root, const char* const _buttonId,
		const std::vector<Target>& _targets)
	{
		auto* const button = juceRmlUi::helper::findChild(_root, _buttonId, false);
		if(!button || _targets.empty())
			return;

		const auto index = m_sections.size();
		m_sections.push_back({ button, _targets });

		juceRmlUi::EventListener::Add(button, Rml::EventId::Click, [this, index](Rml::Event& _event)
		{
			_event.StopPropagation();
			auto* const k = keys();
			if(!k)
				return;
			const auto& section = m_sections[index];
			if(isRunning(section, *k))
				k->cancelLearn();
			else
				k->beginLearnSequence(section.targets);
		});
	}

	void SettingsKeyboard::createRows(Rml::Element* _root, const char* const _rowId, const std::vector<Target>& _targets)
	{
		auto* const templateRow = juceRmlUi::helper::findChild(_root, _rowId, false);
		if(!templateRow)
			return;

		auto* const body = templateRow->GetParentNode();
		const auto rowTemplate = body->RemoveChild(templateRow);

		for(const auto& target : _targets)
		{
			auto* const row = body->AppendChild(rowTemplate->Clone());

			Row entry;
			entry.target = target;
			entry.key = juceRmlUi::helper::findChild(row, "key", false);
			entry.learn = juceRmlUi::helper::findChild(row, "btLearn", false);

			if(auto* const name = juceRmlUi::helper::findChild(row, "name", false))
				name->SetInnerRML(computerKeyTargetLabel(target));

			if(entry.learn)
			{
				juceRmlUi::EventListener::Add(entry.learn, Rml::EventId::Click, [this, target](Rml::Event& _event)
				{
					_event.StopPropagation();
					auto* const k = keys();
					if(!k)
						return;
					if(k->getLearnTarget() == target)
						k->cancelLearn();
					else
						k->beginLearn(target);
				});
			}

			if(auto* const clear = juceRmlUi::helper::findChild(row, "btClear", false))
			{
				juceRmlUi::EventListener::Add(clear, Rml::EventId::Click, [this, target](Rml::Event& _event)
				{
					_event.StopPropagation();
					if(auto* const k = keys())
						k->clear(target);
				});
			}

			m_rows.push_back(entry);
		}
	}

	void SettingsKeyboard::refresh()
	{
		auto* const k = keys();
		if(!k)
			return;

		m_revision = k->getRevision();
		const auto& table = k->getTable();
		const auto& learning = k->getLearnTarget();

		for(const auto& row : m_rows)
		{
			const bool waiting = learning == row.target;

			if(row.key)
			{
				const auto& key = table[row.target];
				if(waiting)
					row.key->SetInnerRML("press a key...");
				else if(!key.valid())
					row.key->SetInnerRML("-");
				else
					row.key->SetInnerRML(Rml::StringUtilities::EncodeRml(key.label.empty()
						? "key " + std::to_string(key.keyCode) : key.label));
			}

			if(row.learn)
				row.learn->SetInnerRML(waiting ? "Cancel" : "Learn");
		}

		for(const auto& section : m_sections)
		{
			if(!section.button)
				continue;
			section.button->SetInnerRML(isRunning(section, *k)
				? "Stop (" + std::to_string(k->getSequenceIndex() + 1) + " of " + std::to_string(k->getSequenceSize()) + ")"
				: std::string("Learn all in order"));
		}
	}

	void SettingsKeyboard::refreshSwitchNote()
	{
		if(!m_switchNote)
			return;
		const bool on = m_editor.isComputerKeyboardEnabled();
		m_switchNote->SetProperty(Rml::PropertyId::Display, on ? Rml::Style::Display::None : Rml::Style::Display::Block);
	}

	void SettingsKeyboard::timerCallback()
	{
		auto* const k = keys();
		if(!k)
			return;

		if(k->getRevision() != m_revision)
			refresh();

		if(m_lastKey && k->getLastKeySerial() != m_lastKeySerial)
		{
			m_lastKeySerial = k->getLastKeySerial();
			m_lastKey->SetInnerRML(Rml::StringUtilities::EncodeRml("Last key: " + k->getLastKey()));
		}
	}
}
