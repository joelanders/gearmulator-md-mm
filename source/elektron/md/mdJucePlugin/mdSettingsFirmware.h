#pragma once

#include <memory>
#include <string>
#include <vector>

#include "jucePluginEditorLib/settingsPlugin.h"
#include "juceUiLib/messageBox.h"

#include "mdCustomFirmware.h"

#include "juce_events/juce_events.h"

namespace Rml
{
	class Element;
}

namespace juceRmlUi
{
	class ElemComboBox;
}

namespace mdJucePlugin
{
	class AudioPluginAudioProcessor;
	class Editor;

	// The "Firmware" settings page: which firmware the machine runs, and emuyia's custom firmware releases to
	// install from GitHub or from a downloaded package. Network and build work runs on the processor's firmware
	// job thread; its results come back here on the message thread, or are dropped once the page is closed.
	class SettingsFirmware : public jucePluginEditorLib::SettingsPlugin,
		private juce::Timer
	{
	public:
		explicit SettingsFirmware(Editor& _editor);
		~SettingsFirmware() override;

		std::string getCategoryName() const override { return "Firmware"; }
		std::string getTemplateName() const override { return "tus_settings_firmware"; }

		void createUi(Rml::Element* _root) override;

	private:
		void timerCallback() override;

		AudioPluginAudioProcessor& processor() const;
		void refreshInstalled();
		void refreshReleases();
		void setStatus(const std::string& _text);
		void onInstalledSelected(int _index);
		void switchTo(uint32_t _index);
		void checkReleases();
		void installSelectedRelease();
		void installFromFile();
		void installPackage(std::vector<uint8_t> _zip);
		// Runs _job on the firmware job thread, or says so if one is still running.
		bool startJob(const std::string& _status, std::function<void(const std::atomic<bool>&)> _job);

		// What a job holds of this page: it must not touch the page itself, which may be gone by then.
		struct PageRef
		{
			std::weak_ptr<bool> alive;
			SettingsFirmware* page = nullptr;
			// Runs _f on the message thread if the page still exists then.
			void post(std::function<void(SettingsFirmware&)> _f) const;
		};
		PageRef ref() { return {m_alive, this}; }

		Editor& m_editor;
		const std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
		juceRmlUi::ElemComboBox* m_installed = nullptr;
		juceRmlUi::ElemComboBox* m_releases = nullptr;
		Rml::Element* m_notes = nullptr;
		Rml::Element* m_status = nullptr;
		std::vector<customFirmware::Release> m_releaseList;
		std::unique_ptr<genericUI::MessageBox::FileDialog> m_fileDialog;
		size_t m_listedCount = 0;
		uint32_t m_listedIndex = 0;
		// The combo notifies on selections made from code too.
		bool m_updatingInstalled = false;
	};
}
