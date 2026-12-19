#include "mdCustomFirmware.h"

#include "baseLib/sha256.h"

#include <algorithm>
#include <map>
#include <mutex>

namespace mdJucePlugin::customFirmware
{
	namespace
	{
		constexpr int g_timeoutMs = 20000;
		constexpr size_t g_maxDownload = 32u << 20;	// her packages are a few hundred KB to 2 MB
		constexpr size_t g_maxRecipe = 16u << 20;
		constexpr const char* g_manifestFormat = "ems-firmware-patch-v1";

		std::string repository(const md::MachineModel _model)
		{
			return _model == md::MachineModel::Monomachine ? "emuyia/ems-monomachine-firmware"
				: "emuyia/ems-machinedrum-firmware";
		}

		std::string deviceName(const md::MachineModel _model)
		{
			return _model == md::MachineModel::Monomachine ? "monomachine" : "machinedrum";
		}

		bool readStream(juce::InputStream& _stream, std::vector<uint8_t>& _data, const size_t _limit, std::string& _error,
			const std::atomic<bool>* _cancel = nullptr)
		{
			_data.clear();
			std::vector<uint8_t> buffer(65536);
			for(;;)
			{
				if(_cancel && _cancel->load())
				{
					_error = "Cancelled.";
					return false;
				}
				const auto n = _stream.read(buffer.data(), static_cast<int>(buffer.size()));
				if(n <= 0)
					break;
				if(_data.size() + static_cast<size_t>(n) > _limit)
				{
					_error = "The download is larger than a firmware package can be.";
					return false;
				}
				_data.insert(_data.end(), buffer.begin(), buffer.begin() + n);
			}
			return true;
		}

		bool httpGet(const std::string& _url, const juce::String& _headers, std::vector<uint8_t>& _data,
			const size_t _limit, std::string& _error, const std::atomic<bool>* _cancel)
		{
			int status = 0;
			const auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
				.withConnectionTimeoutMs(g_timeoutMs)
				.withNumRedirectsToFollow(5)
				.withExtraHeaders("User-Agent: Gearmulator\r\n" + _headers)
				.withStatusCode(&status);
			const auto stream = juce::URL(juce::String(_url)).createInputStream(options);
			if(!stream)
			{
				_error = "GitHub could not be reached. Check the internet connection.";
				return false;
			}
			if(status == 403 || status == 429)
			{
				_error = "GitHub refused the request for now (rate limit). Try again later.";
				return false;
			}
			if(status != 0 && (status < 200 || status >= 300))
			{
				_error = "GitHub answered with status " + std::to_string(status) + ".";
				return false;
			}
			return readStream(*stream, _data, _limit, _error, _cancel);
		}

		bool safeName(const std::string& _name)
		{
			if(_name.empty() || _name.size() > 80 || _name.front() == '.')
				return false;
			return std::all_of(_name.begin(), _name.end(), [](const char _c)
			{
				return (_c >= 'a' && _c <= 'z') || (_c >= 'A' && _c <= 'Z') || (_c >= '0' && _c <= '9')
					|| _c == '-' || _c == '_' || _c == '.';
			});
		}

		bool readEntry(juce::ZipFile& _zip, const juce::String& _filename, std::vector<uint8_t>& _data)
		{
			const juce::ZipFile::ZipEntry* found = nullptr;
			for(int i = 0; i < _zip.getNumEntries(); ++i)
			{
				const auto* entry = _zip.getEntry(i);
				if(entry && entry->filename.fromLastOccurrenceOf("/", false, false) == _filename)
				{
					if(found)
						return false;	// ambiguous
					found = entry;
				}
			}
			if(!found || found->uncompressedSize > static_cast<juce::int64>(g_maxRecipe))
				return false;
			const std::unique_ptr<juce::InputStream> stream(_zip.createStreamForEntry(*found));
			std::string error;
			return stream && readStream(*stream, _data, g_maxRecipe, error);
		}

		std::string toString(const std::vector<uint8_t>& _data)
		{
			return {_data.begin(), _data.end()};
		}

		std::string stringProperty(const juce::var& _object, const char* _name)
		{
			const auto& v = _object[_name];
			return v.isString() ? v.toString().toStdString() : std::string{};
		}

		struct ImageCache
		{
			std::mutex mutex;
			std::map<std::string, std::weak_ptr<const std::vector<uint8_t>>> images;
		};

		ImageCache& imageCache()
		{
			static ImageCache cache;
			return cache;
		}
	}

	std::string releasesPage(const md::MachineModel _model)
	{
		return "https://github.com/" + repository(_model) + "/releases";
	}

	bool fetchReleases(const md::MachineModel _model, std::vector<Release>& _releases, std::string& _error,
		const std::atomic<bool>* _cancel)
	{
		std::vector<uint8_t> body;
		if(!httpGet("https://api.github.com/repos/" + repository(_model) + "/releases?per_page=50",
			"Accept: application/vnd.github+json\r\n", body, 4u << 20, _error, _cancel))
			return false;
		const auto json = juce::JSON::parse(juce::String::fromUTF8(reinterpret_cast<const char*>(body.data()),
			static_cast<int>(body.size())));
		const auto* list = json.getArray();
		if(!list)
		{
			_error = "GitHub returned something that is not a release list.";
			return false;
		}
		std::vector<Release> releases;
		for(const auto& r : *list)
		{
			if(static_cast<bool>(r["draft"]))
				continue;
			const auto* assets = r["assets"].getArray();
			if(!assets)
				continue;
			for(const auto& a : *assets)
			{
				const auto name = stringProperty(a, "name");
				if(name.size() < 10 || name.compare(name.size() - 10, 10, ".patch.zip") != 0)
					continue;
				Release release;
				release.tag = stringProperty(r, "tag_name");
				release.title = stringProperty(r, "name");
				release.prerelease = static_cast<bool>(r["prerelease"]);
				release.published = stringProperty(r, "published_at");
				release.assetName = name;
				release.assetUrl = stringProperty(a, "browser_download_url");
				release.assetSize = static_cast<int64_t>(static_cast<juce::int64>(a["size"]));
				if(release.assetUrl.rfind("https://github.com/", 0) == 0)
					releases.push_back(std::move(release));
				break;
			}
		}
		std::stable_sort(releases.begin(), releases.end(), [](const Release& _a, const Release& _b)
		{
			return _a.published > _b.published;
		});
		_releases = std::move(releases);
		return true;
	}

	bool download(const std::string& _url, std::vector<uint8_t>& _data, std::string& _error,
		const std::atomic<bool>* _cancel)
	{
		return httpGet(_url, {}, _data, g_maxDownload, _error, _cancel);
	}

	Store::Store(juce::File _folder, const md::MachineModel _model) : m_folder(std::move(_folder)), m_model(_model)
	{
	}

	std::vector<Installed> Store::list() const
	{
		std::vector<Installed> result;
		if(m_folder == juce::File() || !m_folder.isDirectory())
			return result;
		for(const auto& entry : juce::RangedDirectoryIterator(m_folder, false, "*", juce::File::findDirectories))
		{
			const auto folder = entry.getFile();
			const auto name = folder.getFileName().toStdString();
			if(!safeName(name) || !folder.getChildFile("recipe.json").existsAsFile())
				continue;
			Installed installed;
			installed.name = name;
			installed.folder = folder;
			const auto manifest = juce::JSON::parse(folder.getChildFile("manifest.json"));
			installed.channel = stringProperty(manifest, "channel");
			installed.provenance = stringProperty(manifest, "provenance");
			result.push_back(std::move(installed));
		}
		std::sort(result.begin(), result.end(), [](const Installed& _a, const Installed& _b)
		{
			return _a.name < _b.name;
		});
		return result;
	}

	bool Store::find(const std::string& _name, Installed& _installed) const
	{
		for(auto& installed : list())
		{
			if(installed.name == _name)
			{
				_installed = std::move(installed);
				return true;
			}
		}
		return false;
	}

	bool Store::install(const std::vector<uint8_t>& _zip, const std::vector<uint8_t>& _officialRom,
		std::string& _name, std::string& _error) const
	{
		juce::MemoryInputStream input(_zip.data(), _zip.size(), false);
		juce::ZipFile zip(input);
		std::vector<uint8_t> manifestData, recipeData;
		if(!readEntry(zip, "manifest.json", manifestData) || !readEntry(zip, "recipe.json", recipeData))
		{
			_error = "The file is not a firmware package: it needs one manifest.json and one recipe.json.";
			return false;
		}

		const auto manifest = juce::JSON::parse(juce::String::fromUTF8(
			reinterpret_cast<const char*>(manifestData.data()), static_cast<int>(manifestData.size())));
		if(stringProperty(manifest, "format") != g_manifestFormat)
		{
			_error = "The package uses a format this version does not know.";
			return false;
		}
		if(stringProperty(manifest, "device") != deviceName(m_model))
		{
			_error = "The package is for the " + stringProperty(manifest, "device") + ", not this machine.";
			return false;
		}
		const auto recipeSha = stringProperty(manifest["recipe"], "sha256");
		if(!recipeSha.empty() && baseLib::SHA256(recipeData).toString() != juce::String(recipeSha).toLowerCase().toStdString())
		{
			_error = "The package is damaged: its recipe does not match the checksum in its manifest.";
			return false;
		}

		const auto recipe = toString(recipeData);
		md::cfw::RecipeInfo info;
		if(!md::cfw::readRecipeInfo(info, recipe, _error))
			return false;
		if(info.model != m_model || !safeName(info.name))
		{
			_error = "The package's recipe does not fit this machine.";
			return false;
		}
		std::vector<uint8_t> image;
		if(!md::cfw::applyRecipe(image, _officialRom, recipe, _error))
			return false;

		// Write next to the destination, then swap it in.
		if(m_folder == juce::File() || !m_folder.createDirectory())
		{
			_error = "The folder " + m_folder.getFullPathName().toStdString() + " could not be created.";
			return false;
		}
		const auto target = m_folder.getChildFile(info.name);
		const auto temp = m_folder.getNonexistentChildFile("." + info.name + "-incoming", "", false);
		const bool written = temp.createDirectory()
			&& temp.getChildFile("recipe.json").replaceWithData(recipeData.data(), recipeData.size())
			&& temp.getChildFile("manifest.json").replaceWithData(manifestData.data(), manifestData.size());
		const auto old = m_folder.getNonexistentChildFile("." + info.name + "-old", "", false);
		const bool moved = written && (!target.exists() || target.moveFileTo(old)) && temp.moveFileTo(target);
		if(!moved)
		{
			if(!target.exists() && old.exists())
				old.moveFileTo(target);
			temp.deleteRecursively();
			_error = "The package could not be written to " + m_folder.getFullPathName().toStdString() + ".";
			return false;
		}
		old.deleteRecursively();
		_name = info.name;
		return true;
	}

	std::shared_ptr<const std::vector<uint8_t>> Store::image(const std::string& _name,
		const std::vector<uint8_t>& _officialRom, std::string& _error) const
	{
		Installed installed;
		if(!find(_name, installed))
		{
			_error = "The custom firmware " + _name + " is not installed.";
			return {};
		}
		juce::MemoryBlock block;
		if(!installed.folder.getChildFile("recipe.json").loadFileAsData(block) || block.getSize() > g_maxRecipe)
		{
			_error = "The recipe of " + _name + " could not be read.";
			return {};
		}
		const std::string recipe(static_cast<const char*>(block.getData()), block.getSize());
		const auto key = std::to_string(static_cast<int>(m_model)) + ":" + baseLib::SHA256(
			reinterpret_cast<const uint8_t*>(recipe.data()), recipe.size()).toString();

		auto& cache = imageCache();
		{
			const std::lock_guard lock(cache.mutex);
			if(auto cached = cache.images[key].lock())
				return cached;
		}
		auto image = std::make_shared<std::vector<uint8_t>>();
		if(!md::cfw::applyRecipe(*image, _officialRom, recipe, _error))
			return {};
		std::shared_ptr<const std::vector<uint8_t>> result = std::move(image);
		const std::lock_guard lock(cache.mutex);
		if(auto cached = cache.images[key].lock())
			return cached;
		cache.images[key] = result;
		return result;
	}
}
