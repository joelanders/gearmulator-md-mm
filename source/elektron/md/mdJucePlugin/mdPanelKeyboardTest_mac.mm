#import <AppKit/AppKit.h>

namespace
{
	// Expose the test event as current for the duration of the NSView callback,
	// without posting to the window server or relying on a foreground window.
	NSEvent* g_testPanelKeyEvent = nil;
}

@interface GearmulatorPanelKeyboardTestApplication : NSApplication
@end

@implementation GearmulatorPanelKeyboardTestApplication
- (NSEvent*)currentEvent
{
	return g_testPanelKeyEvent ? g_testPanelKeyEvent : [super currentEvent];
}
@end

namespace mdJucePlugin
{
	void initialiseTestPanelApplication()
	{
		[GearmulatorPanelKeyboardTestApplication sharedApplication];
	}

	void sendTestPanelKey(void* _nativeView, const unsigned short _keyCode,
		const unsigned short _character, const bool _down, const bool _repeat, const bool _command)
	{
		@autoreleasepool
		{
			NSView* view = static_cast<NSView*>(_nativeView);
			const auto type = _down ? NSEventTypeKeyDown : NSEventTypeKeyUp;
			NSString* text = [NSString stringWithCharacters:&_character length:1];
			// Dispatch inside this test process. Core Graphics does not see
			// these events, as can also happen with keys forwarded by a host.
			g_testPanelKeyEvent = [NSEvent keyEventWithType:type location:NSZeroPoint
				modifierFlags:_command ? NSEventModifierFlagCommand : 0
				timestamp:[NSProcessInfo processInfo].systemUptime windowNumber:view.window.windowNumber
				context:nil characters:text charactersIgnoringModifiers:text isARepeat:_repeat keyCode:_keyCode];
			if(_down)
				[view keyDown:g_testPanelKeyEvent];
			else
				[view keyUp:g_testPanelKeyEvent];
			g_testPanelKeyEvent = nil;
		}
	}
}
