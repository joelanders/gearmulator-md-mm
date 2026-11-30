#pragma once

namespace mdJucePlugin::computerKeyboard
{
	// Whether the computer keyboard operates the front panel. The standalone app and the plug-ins keep
	// separate switches: in a DAW the panel would take Space, the arrows and letters from the host's own
	// shortcuts while the plug-in window has keyboard focus, so plug-ins start with it off.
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
}
