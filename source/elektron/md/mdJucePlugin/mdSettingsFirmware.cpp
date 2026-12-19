#include "mdSettingsFirmware.h"

#include "mdEditor.h"
#include "mdPluginProcessor.h"

#include "juceRmlUi/rmlElemComboBox.h"
#include "juceRmlUi/rmlEventListener.h"
#include "juceRmlUi/rmlHelper.h"

#include "RmlUi/Core/Element.h"
#include "RmlUi/Core/StringUtilities.h"

#include <algorithm>

namespace mdJucePlugin
{
	namespace
	{
		constexpr size_t g_maxPackageFile = 32u << 20;

		std::string packageName(const customFirmware::Release& _release)
		{
			const std::string suffix = ".patch.zip";
			auto name = _release.assetName;
			if(name.size() > suffix.size())
				name.resize(name.size() - suffix.size());
			return name;
		}
	}

	SettingsFirmware::SettingsFirmware(Editor& _editor)
		: SettingsPlugin(_editor.getProcessor())
		, m_editor(_editor)
	{
	}

	SettingsFirmware::~SettingsFirmware()
	{
		stopTimer();
	}

	std::string SettingsFirmware::getTemplateName() const
	{
		// The editor loads only the settings templates whose file name carries the product name
		return "tus_settings_firmware_" + m_editor.getSettingsTemplateSuffix();
	}

	AudioPluginAudioProcessor& SettingsFirmware::processor() const
	{
		return static_cast<AudioPluginAudioProcessor&>(m_editor.getProcessor());
	}

	void SettingsFirmware::createUi(Rml::Element* _root)
	{
		m_installed = juceRmlUi::helper::findChildT<juceRmlUi::ElemComboBox>(_root, "firmwareInstalled", false);
		m_releases = juceRmlUi::helper::findChildT<juceRmlUi::ElemComboBox>(_root, "firmwareReleases", false);
		m_notes = juceRmlUi::helper::findChild(_root, "firmwareNotes", false);
		m_status = juceRmlUi::helper::findChild(_root, "firmwareStatus", false);

		if(m_installed)
		{
			m_installed->onValueChanged.addListener([this](const float _value)
			{
				if(m_updatingInstalled)
					return;
				// Handled after the combo's own change: onInstalledSelected selects the running firmware again,
				// and from inside the change the combo would then set the chosen index again, without end.
				ref().post([index = static_cast<int>(_value)](SettingsFirmware& _page)
				{
					_page.onInstalledSelected(index);
				});
			});
		}

		const auto bind = [_root](const char* _id, std::function<void()> _action)
		{
			if(auto* const button = juceRmlUi::helper::findChild(_root, _id, false))
				juceRmlUi::EventListener::AddClick(button, std::move(_action));
		};
		bind("btFirmwareCheck", [this] { checkReleases(); });
		bind("btFirmwareInstall", [this] { installSelectedRelease(); });
		bind("btFirmwareInstallFile", [this] { installFromFile(); });
		bind("btFirmwareReleasesPage", [this]
		{
			juce::URL(customFirmware::releasesPage(processor().getModel())).launchInDefaultBrowser();
		});
		bind("btFirmwareFolder", [this]
		{
			const auto& folder = processor().getFirmwareStore().getFolder();
			if(folder != juce::File() && folder.createDirectory())
				folder.revealToUser();
		});

		if(m_notes)
		{
			const auto songs = processor().getModel() == md::MachineModel::Monomachine ? "13 to 24" : "13 to 32";
			m_notes->SetInnerRML(Rml::StringUtilities::EncodeRml(std::string(
				"Switching keeps the machine's memory, as a firmware update on the real machine does, and saves the "
				"project as it was to a backup file first. Custom firmware uses some memory differently: songs ")
				+ songs + " may be damaged by a switch, so keep what you need from them first. A project made with "
				"custom firmware needs that firmware installed to load. Custom firmware runs without some of the "
				"speedups of the official OS, so it takes more CPU."));
		}

		processor().refreshInstalledFirmware();
		refreshInstalled();
		refreshReleases();
		startTimerHz(2);
	}

	void SettingsFirmware::timerCallback()
	{
		// A project load switches the firmware as well.
		if(processor().getFirmwareNames().size() != m_listedCount || processor().getFirmwareIndex() != m_listedIndex)
			refreshInstalled();
	}

	void SettingsFirmware::refreshInstalled()
	{
		const auto& names = processor().getFirmwareNames();
		m_listedCount = names.size();
		m_listedIndex = processor().getFirmwareIndex();
		if(!m_installed)
			return;
		m_updatingInstalled = true;
		m_installed->setOptions(std::vector<Rml::String>(names.begin(), names.end()));
		if(m_listedIndex < names.size())
			m_installed->setSelectedIndex(m_listedIndex, false);
		m_updatingInstalled = false;
	}

	void SettingsFirmware::refreshReleases()
	{
		if(!m_releases)
			return;
		const auto ids = processor().getFirmwareIds();
		std::vector<Rml::String> options;
		for(const auto& release : m_releaseList)
		{
			const auto name = packageName(release);
			auto text = name;
			if(release.prerelease && name.find("beta") == std::string::npos)
				text += " (beta)";
			if(std::find(ids.begin(), ids.end(), name) != ids.end())
				text += " - installed";
			options.push_back(text);
		}
		if(options.empty())
			options.emplace_back("-");
		const auto selected = m_releases->getSelectedIndex();
		m_releases->setOptions(options);
		m_releases->setSelectedIndex(selected >= 0 && static_cast<size_t>(selected) < options.size()
			? static_cast<size_t>(selected) : 0, false);
	}

	void SettingsFirmware::setStatus(const std::string& _text)
	{
		if(m_status)
			m_status->SetInnerRML(Rml::StringUtilities::EncodeRml(_text.empty() ? std::string(" ") : _text));
	}

	void SettingsFirmware::PageRef::post(std::function<void(SettingsFirmware&)> _f) const
	{
		juce::MessageManager::callAsync([alive = alive, page = page, f = std::move(_f)]
		{
			// The page is destroyed on the message thread too, so it cannot go away while this runs.
			if(!alive.expired())
				f(*page);
		});
	}

	bool SettingsFirmware::startJob(const std::string& _status, std::function<void(const std::atomic<bool>&)> _job)
	{
		if(!processor().startFirmwareJob(std::move(_job)))
		{
			setStatus("Another firmware task is still running. Try again once it has finished.");
			return false;
		}
		setStatus(_status);
		return true;
	}

	void SettingsFirmware::onInstalledSelected(const int _index)
	{
		if(m_updatingInstalled)
			return;
		const auto current = processor().getFirmwareIndex();
		const auto& names = processor().getFirmwareNames();
		if(_index < 0 || static_cast<size_t>(_index) >= names.size() || static_cast<uint32_t>(_index) == current)
			return;

		// Stays on the running one until the switch is done.
		if(m_installed)
		{
			m_updatingInstalled = true;
			m_installed->setSelectedIndex(current, false);
			m_updatingInstalled = false;
		}

		const auto index = static_cast<uint32_t>(_index);
		const auto songs = processor().getModel() == md::MachineModel::Monomachine ? "13 to 24" : "13 to 32";
		genericUI::MessageBox::showYesNo(genericUI::MessageBox::Icon::Warning, "Switch firmware?",
			"The machine restarts with " + names[index] + " and keeps its memory, as after a firmware update on "
			"the real machine.\n\nSongs " + songs + " may be damaged by the switch. The project as it is now is "
			"saved to a backup file first.\n\nSwitch now?",
			[alive = std::weak_ptr<bool>(m_alive), this, index](const genericUI::MessageBox::Result _result)
			{
				if(_result == genericUI::MessageBox::Result::Yes && !alive.expired())
					switchTo(index);
			});
	}

	void SettingsFirmware::switchTo(const uint32_t _index)
	{
		const auto ids = processor().getFirmwareIds();
		if(_index >= ids.size())
			return;

		const auto finish = [](SettingsFirmware& _page, const uint32_t _target,
			std::shared_ptr<const std::vector<uint8_t>> _image)
		{
			std::string result;
			_page.processor().switchFirmware(_target, std::move(_image), result);
			_page.refreshInstalled();
			_page.setStatus(result);
		};

		if(_index == 0)
		{
			finish(*this, 0, nullptr);
			return;
		}

		// Building takes a moment, so it runs on the job thread; the switch itself then runs here.
		auto official = processor().getOfficialFirmwareImage();
		if(official.empty())
		{
			setStatus("The official firmware image was not found.");
			return;
		}
		const auto store = processor().getFirmwareStore();
		const auto id = ids[_index];
		startJob("Preparing " + id + "...", [page = ref(), store, id, official = std::move(official), _index, finish](
			const std::atomic<bool>&)
		{
			std::string error;
			auto image = store.image(id, official, error);
			page.post([image, error, _index, finish](SettingsFirmware& _page)
			{
				if(!image)
				{
					_page.setStatus(error);
					return;
				}
				finish(_page, _index, image);
			});
		});
	}

	void SettingsFirmware::checkReleases()
	{
		const auto model = processor().getModel();
		startJob("Asking GitHub for releases...", [page = ref(), model](const std::atomic<bool>& _cancel)
		{
			std::vector<customFirmware::Release> releases;
			std::string error;
			const bool ok = customFirmware::fetchReleases(model, releases, error, &_cancel);
			page.post([ok, releases = std::move(releases), error](SettingsFirmware& _page)
			{
				if(!ok)
				{
					_page.setStatus(error);
					return;
				}
				_page.m_releaseList = releases;
				if(_page.m_releases)
					_page.m_releases->setSelectedIndex(0, false);
				_page.refreshReleases();
				_page.setStatus(releases.empty() ? "No releases with a firmware package were found."
					: std::to_string(releases.size()) + " releases found. Choose one and press Install.");
			});
		});
	}

	void SettingsFirmware::installSelectedRelease()
	{
		const auto index = m_releases ? m_releases->getSelectedIndex() : -1;
		if(index < 0 || static_cast<size_t>(index) >= m_releaseList.size())
		{
			setStatus("Press Check for releases first, then choose one.");
			return;
		}
		const auto release = m_releaseList[static_cast<size_t>(index)];
		auto official = processor().getOfficialFirmwareImage();
		if(official.empty())
		{
			setStatus("The official firmware image was not found.");
			return;
		}
		const auto store = processor().getFirmwareStore();
		startJob("Downloading " + release.assetName + "...", [page = ref(), store, release,
			official = std::move(official)](const std::atomic<bool>& _cancel)
		{
			std::vector<uint8_t> zip;
			std::string error, name;
			const bool ok = customFirmware::download(release.assetUrl, zip, error, &_cancel)
				&& store.install(zip, official, name, error);
			page.post([ok, name, error](SettingsFirmware& _page)
			{
				_page.processor().refreshInstalledFirmware();
				_page.refreshInstalled();
				_page.refreshReleases();
				_page.setStatus(ok ? "Installed " + name + ". Choose it under Running to switch to it."
					: "Not installed. " + error);
			});
		});
	}

	void SettingsFirmware::installFromFile()
	{
		genericUI::MessageBox::FileDialogDesc desc;
		desc.title = "Choose a custom firmware package (.patch.zip)";
		desc.initialPath = juce::File::getSpecialLocation(juce::File::userHomeDirectory)
			.getChildFile("Downloads").getFullPathName().toStdString();
		desc.patterns = "*.zip";
		desc.flags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
		// Owned by this page: closing the page cancels the dialog without calling back.
		m_fileDialog = genericUI::MessageBox::showFileDialog(desc, [this](const std::vector<std::string>& _files)
		{
			if(_files.empty())
				return;
			const juce::File file(juce::String::fromUTF8(_files.front().c_str()));
			juce::MemoryBlock data;
			if(file.getSize() > static_cast<juce::int64>(g_maxPackageFile) || !file.loadFileAsData(data))
			{
				setStatus("The file could not be read, or is too large to be a firmware package.");
				return;
			}
			const auto* bytes = static_cast<const uint8_t*>(data.getData());
			installPackage(std::vector<uint8_t>(bytes, bytes + data.getSize()));
		});
	}

	void SettingsFirmware::installPackage(std::vector<uint8_t> _zip)
	{
		auto official = processor().getOfficialFirmwareImage();
		if(official.empty())
		{
			setStatus("The official firmware image was not found.");
			return;
		}
		const auto store = processor().getFirmwareStore();
		startJob("Installing...", [page = ref(), store, zip = std::move(_zip), official = std::move(official)](
			const std::atomic<bool>&)
		{
			std::string error, name;
			const bool ok = store.install(zip, official, name, error);
			page.post([ok, name, error](SettingsFirmware& _page)
			{
				_page.processor().refreshInstalledFirmware();
				_page.refreshInstalled();
				_page.refreshReleases();
				_page.setStatus(ok ? "Installed " + name + ". Choose it under Running to switch to it."
					: "Not installed. " + error);
			});
		});
	}
}
