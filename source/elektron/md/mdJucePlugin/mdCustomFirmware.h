#pragma once

#include "mdLib/mdcfw.h"
#include "mdLib/mdtypes.h"

#include "juce_core/juce_core.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mdJucePlugin::customFirmware
{
	// emuyia's custom firmware: the releases on GitHub that carry a recipe package
	// (*.patch.zip), the packages installed in this product's data folder, and the images built from
	// them and the user's official firmware image. See mdLib/mdcfw.h for the recipes themselves.

	struct Release
	{
		std::string tag;			// "26B09-beta"
		std::string title;
		bool prerelease = false;
		std::string published;		// ISO 8601
		std::string assetName;		// "mm-26B09-064230-beta.patch.zip"
		std::string assetUrl;
		int64_t assetSize = 0;
	};

	std::string releasesPage(md::MachineModel _model);

	// Blocking network calls, for a background thread. Newest release first. Setting _cancel stops a transfer.
	bool fetchReleases(md::MachineModel _model, std::vector<Release>& _releases, std::string& _error,
		const std::atomic<bool>* _cancel = nullptr);
	bool download(const std::string& _url, std::vector<uint8_t>& _data, std::string& _error,
		const std::atomic<bool>* _cancel = nullptr);

	struct Installed
	{
		std::string name;			// the recipe's output name, "mm-26B09-064230-beta"
		std::string channel;		// "beta", "release"
		std::string provenance;		// as the package states it, "audited" for example
		juce::File folder;
	};

	class Store
	{
	public:
		Store(juce::File _folder, md::MachineModel _model);

		const juce::File& getFolder() const { return m_folder; }

		// Sorted by name, which sorts em's version codes by date.
		std::vector<Installed> list() const;
		bool find(const std::string& _name, Installed& _installed) const;

		// Checks a .patch.zip, builds it once against the official image to prove that it works on this
		// machine, then installs it under its output name. An installed package of the same name is replaced.
		bool install(const std::vector<uint8_t>& _zip, const std::vector<uint8_t>& _officialRom,
			std::string& _name, std::string& _error) const;

		// The image of an installed firmware, built from the official one. Shared by all instances of the
		// process while any of them holds it.
		std::shared_ptr<const std::vector<uint8_t>> image(const std::string& _name,
			const std::vector<uint8_t>& _officialRom, std::string& _error) const;

	private:
		const juce::File m_folder;
		const md::MachineModel m_model;
	};
}
