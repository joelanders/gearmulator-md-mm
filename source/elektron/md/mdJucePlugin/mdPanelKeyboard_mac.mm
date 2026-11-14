#import <AppKit/AppKit.h>

namespace mdJucePlugin
{
	int currentPanelNativeKeyCode(const bool _keyPress, bool* const _repeat)
	{
		NSEvent* event = [NSApp currentEvent];
		const auto type = [event type];
		// JUCE can also report a release during key-down, for Command shortcuts
		// and key equivalents whose view will not receive the actual key-up.
		if(type != NSEventTypeKeyDown && (_keyPress || type != NSEventTypeKeyUp))
			return -1;
		if(_repeat) *_repeat = [event isARepeat];
		return static_cast<int>([event keyCode]);
	}
}
