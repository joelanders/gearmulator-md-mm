#include "mdEditor.h"
#include "mdPluginEditorState.h"
#include "mdComputerKeyboard.h"
#include "mdPluginProcessor.h"
#include "juceRmlUi/juceRmlComponent.h"
#include "juceRmlUi/rmlInterfaces.h"
#include "RmlUi/Core/Context.h"
#include "RmlUi/Core/ComputedValues.h"
#include "RmlUi/Core/ElementDocument.h"
#include "synthLib/realtimeInstrumentation.h"
#include "synthLib/plugin.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace juceRmlUi
{
	struct RenderingTestAccess
	{
		static void update(RmlComponent& panel) { panel.update(); }
	};
}

namespace mdJucePlugin
{
#if JUCE_MAC
	void initialiseTestPanelApplication();
	void sendTestPanelKey(void* _nativeView, unsigned short _keyCode, unsigned short _character,
		bool _down, bool _repeat, bool _command = false);
#endif

	struct EditorIdentityTestAccess
	{
		static void release(Editor& _editor, int _key) { _editor.setPanelKey(_key, false); }
		static void loseFocus(Editor& _editor) { _editor.globalFocusChanged(nullptr); }
		static bool poll(Editor& e, int flags) { return e.releaseInactivePanelKeys(juce::ModifierKeys(flags)); }
		static void queue(Editor& e, md::PanelControl control) { e.queuePanelPulse(control); }
		static void tickQueue(Editor& e) { e.servicePanelQueue(); }
		static void acknowledgeQueuedDown(Editor& e)
		{
			if(!e.m_panelSteps.empty() && e.m_panelSteps.front().press) e.m_panelSteps.pop_front();
		}
	};
}

namespace
{
	void require(bool _ok, const char* _message)
	{
		if(!_ok) throw std::runtime_error(_message);
	}

	using Rows = std::array<uint8_t, 7>;
	struct Capture
	{
		synthLib::RealtimeInstrumentation& instrumentation;
		Rows rows{};
		std::vector<md::PanelPacket> drain()
		{
			std::vector<md::PanelPacket> packets;
			synthLib::RealtimeEvent event;
			while(instrumentation.popTimelineEvent(event))
				if(event.kind == synthLib::RealtimeEventKind::PanelInput)
				{
					require(event.command >= 0x20 && event.command <= 0x26,
						"keyboard unexpectedly emitted an encoder command");
					rows[event.command - 0x20] = event.argument;
					packets.push_back({static_cast<uint8_t>(event.command),
						static_cast<uint8_t>(event.argument)});
				}
			return packets;
		}
	};
}

int main()
{
	try
	{
#if JUCE_MAC
		mdJucePlugin::initialiseTestPanelApplication();
#endif
		juce::ScopedJuceInitialiser_GUI gui;
#if defined(MD_KEYBOARD_TEST_MM)
		constexpr auto model = md::MachineModel::Monomachine;
		const std::array<md::PanelPacket, 6> expected{{
			{0x23, 0x80}, {0x24, 0x02}, {0x24, 0x01},
			{0x23, 0x40}, {0x23, 0x10}, {0x23, 0x20}}};
#else
		constexpr auto model = md::MachineModel::Machinedrum;
		const std::array<md::PanelPacket, 6> expected{{
			{0x23, 0x20}, {0x23, 0x80}, {0x23, 0x40},
			{0x24, 0x10}, {0x24, 0x08}, {0x23, 0x10}}};
#endif
		const std::array<int, 6> keys{{juce::KeyPress::leftKey, juce::KeyPress::rightKey,
			juce::KeyPress::downKey, juce::KeyPress::upKey,
			juce::KeyPress::returnKey, juce::KeyPress::backspaceKey}};
		mdJucePlugin::AudioPluginAudioProcessor processor(model,
			mdJucePlugin::AudioPluginAudioProcessor::EphemeralConfig{std::string{}}, false);
		processor.setForceSoftwareRendererForSession(true);
		// This processor is not the standalone wrapper, where the keyboard starts switched on.
		processor.getConfig().setValue(mdJucePlugin::computerKeyboard::pluginConfigKey, true);
		auto& state = static_cast<mdJucePlugin::PluginEditorState&>(processor.getOrCreateEditorState());
		auto* editor = dynamic_cast<mdJucePlugin::Editor*>(state.getEditor());
		require(editor != nullptr, "editor missing");
		auto* panel = editor->getRmlComponent();
		panel->addToDesktop(0);
		panel->setVisible(true);
		panel->toFront(true);
		// Window mapping/focus can be asynchronous under a desktop window manager.
		// Do not silently skip the modifier path when running without native focus.
		for(int attempt = 0; attempt < 20 && !panel->hasKeyboardFocus(true); ++attempt)
		{
			panel->grabKeyboardFocus();
			if(!panel->hasKeyboardFocus(true)) juce::Thread::sleep(10);
		}
		auto* peer = panel->getPeer();
		require(peer != nullptr, "native peer missing");
		require(panel->hasKeyboardFocus(true), "test panel did not acquire native keyboard focus");
		auto& instrumentation = processor.getPlugin().getRealtimeInstrumentation();
		instrumentation.setEnabled(true);
		instrumentation.reset();
		Capture capture{instrumentation};
		juceRmlUi::RmlInterfaces::ScopedAccess access(*panel);
		auto& context = *panel->getContext();
		context.Update();
		editor->getDocument()->Focus();

		// Nothing is bound until learned. Install a map like one a user could make, close to nerazin's
		// original layout, with FUNCTION on the backtick key.
		using Target = mdJucePlugin::computerKeyboard::Target;
		auto& keyMap = processor.getComputerKeyboard();
		require(!keyMap.find('1', -1) && !keyMap.find(juce::KeyPress::leftKey, -1), "a new map was not empty");
		constexpr int functionKey = '`';
		{
			struct Binding { int key; md::PanelControl control; };
			std::vector<Binding> bindings = {
				{juce::KeyPress::leftKey, md::PanelControl::Left}, {juce::KeyPress::rightKey, md::PanelControl::Right},
				{juce::KeyPress::downKey, md::PanelControl::Down}, {juce::KeyPress::upKey, md::PanelControl::Up},
				{juce::KeyPress::returnKey, md::PanelControl::Enter}, {juce::KeyPress::backspaceKey, md::PanelControl::Exit},
				{'J', md::PanelControl::Record}, {'K', md::PanelControl::Play}, {'L', md::PanelControl::Stop},
				{'O', md::PanelControl::Kit}, {'N', md::PanelControl::Scale}, {'\\', md::PanelControl::Tempo},
				{'B', md::PanelControl::BankGroup}, {'Z', md::PanelControl::BankA}, {'X', md::PanelControl::BankB},
				{'C', md::PanelControl::BankC}, {'V', md::PanelControl::BankD}, {functionKey, md::PanelControl::Function},
#if defined(MD_KEYBOARD_TEST_MM)
				{'P', md::PanelControl::SongEnable}, {'M', md::PanelControl::TrigSelect},
				{'[', md::PanelControl::DataPageBackward}, {']', md::PanelControl::DataPageForward},
				{'A', md::PanelControl::Track1}, {'S', md::PanelControl::Track2}, {'D', md::PanelControl::Track3},
				{'F', md::PanelControl::Track4}, {'G', md::PanelControl::Track5}, {'H', md::PanelControl::Track6},
#else
				{'P', md::PanelControl::PatternSong}, {'M', md::PanelControl::ClassicExtended},
				{']', md::PanelControl::SynthesisEffectsRouting},
#endif
			};
			constexpr char trigs[] = "12345678QWERTYUI";
			for(int i = 0; i < 16; ++i)
				bindings.push_back({trigs[i], static_cast<md::PanelControl>(static_cast<int>(md::PanelControl::Trigger1) + i)});
			for(const auto& binding : bindings)
				keyMap.bind(Target::button(binding.control), {binding.key, -1, "test"});
			for(int i = 0; i < 8; ++i)
				keyMap.bind(Target::push(static_cast<md::PanelEncoder>(i)), {juce::KeyPress::F1Key + i, -1, "test"});
		}

		const char* phase = "navigation and mouse chords";
		const auto press = [&](int _key, int _mods = 0)
		{
			if(!peer->handleKeyPress(juce::KeyPress(_key, juce::ModifierKeys(_mods), 0)))
				throw std::runtime_error("panel key " + std::to_string(_key) + " (modifiers "
					+ std::to_string(_mods) + ") was not consumed during " + phase);
		};
		const auto mouse = [&](const char* _id, bool _down, int _mods = 0)
		{
			auto* element = editor->getDocument()->GetElementById(_id);
			require(element != nullptr, "mouse target missing");
			const auto offset = element->GetAbsoluteOffset(Rml::BoxArea::Border);
			const auto size = element->GetBox().GetSize(Rml::BoxArea::Border);
			context.ProcessMouseMove(static_cast<int>(offset.x + size.x * 0.5f),
				static_cast<int>(offset.y + size.y * 0.5f), _mods);
			if(_down) context.ProcessMouseButtonDown(0, _mods);
			else context.ProcessMouseButtonUp(0, _mods);
		};
		const auto element = [&](const std::string& id)
		{
			auto* result = editor->getDocument()->GetElementById(id);
			if(!result) throw std::runtime_error("feedback element missing: " + id);
			return result;
		};
		const auto feedback = [&](const std::string& id, bool down)
		{
			if(element(id)->IsClassSet("keyboardHeld") != down)
				throw std::runtime_error("wrong keyboard feedback on " + id + " during " + phase);
		};
		const auto appearance = [&](const std::string& id)
		{
			context.Update();
			const auto& style = element(id)->GetComputedValues();
			return std::make_tuple(style.background_color(), style.color(), style.opacity());
		};
		const auto noKeyboardFeedback = [&]
		{
			Rml::ElementList held;
			editor->getDocument()->GetElementsByClassName(held, "keyboardHeld");
			require(held.empty(), "cancelled or rejected key left visual feedback");
		};

		// Exercise the native Shift transition before the Rml mouse event. Passing
		// KM_SHIFT only to the mouse helper missed the accidental FUNCTION press.
		phase = "Shift-click trig regression";
		for(int trig = 0; trig < 16; ++trig)
		{
			panel->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
			require(capture.drain().empty(), "bare Shift injected FUNCTION before the mouse click");
			const auto id = "trigKey" + std::to_string(trig);
			mouse(id.c_str(), true, Rml::Input::KM_SHIFT);
			mouse(id.c_str(), false, Rml::Input::KM_SHIFT);
			capture.drain();
			Rows held{};
			held[trig / 8] = static_cast<uint8_t>(1u << (trig % 8));
			require(capture.rows == held, "Shift-click trig injected FUNCTION instead of a plain trig hold");
			panel->modifierKeysChanged(juce::ModifierKeys());
			capture.drain();
			require(capture.rows == Rows{}, "releasing Shift left a mouse trig held");
		}
		// The same collision affected transport, navigation, page and MM track
		// buttons. Keyboard arrows and encoder switches must remain plain targets
		// while Shift belongs to a mouse hold (including a multi-trig p-lock).
		phase = "Shift mouse and keyboard combinations";
		struct MouseBinding { const char* id; md::PanelControl control; };
		const MouseBinding mouseBindings[] = {
			{"trigKey0", md::PanelControl::Trigger1},
			{"btRec", md::PanelControl::Record}, {"btPlay", md::PanelControl::Play},
			{"btStop", md::PanelControl::Stop}, {"btUp", md::PanelControl::Up},
#if defined(MD_KEYBOARD_TEST_MM)
			{"btDataNext", md::PanelControl::DataPageForward},
			{"btTrack1", md::PanelControl::Track1}, {"btTrack6", md::PanelControl::Track6},
#else
			{"btSynth", md::PanelControl::SynthesisEffectsRouting},
#endif
		};
		for(const auto& binding : mouseBindings)
		{
			panel->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
			mouse(binding.id, true, Rml::Input::KM_SHIFT);
			mouse(binding.id, false, Rml::Input::KM_SHIFT);
			capture.drain();
			Rows held{};
			const auto packet = *md::panelPacket(model, binding.control);
			held[packet.row - 0x20] = packet.mask;
			if(binding.control == md::PanelControl::Trigger1)
			{
				mouse("trigKey15", true, Rml::Input::KM_SHIFT);
				mouse("trigKey15", false, Rml::Input::KM_SHIFT);
				held[1] = 0x80;
			}
			capture.drain();
			require(capture.rows == held, "Shift-click added an unwanted secondary function");
			for(const int key : {juce::KeyPress::rightKey, juce::KeyPress::F1Key})
			{
				press(key, juce::ModifierKeys::shiftModifier);
				capture.drain();
				auto combined = held;
				const auto target = key == juce::KeyPress::rightKey ? expected[1]
					: *md::panelEncoderPressPacket(model, md::PanelEncoder::DataEntryA);
				combined[target.row - 0x20] |= target.mask;
				require(capture.rows == combined, "keyboard target injected FUNCTION into a mouse hold");
				mdJucePlugin::EditorIdentityTestAccess::release(*editor, key);
				capture.drain();
				require(capture.rows == held, "keyboard release disturbed the mouse hold");
			}
			mouse("encA", true, Rml::Input::KM_SHIFT | Rml::Input::KM_ALT);
			capture.drain();
			auto encoderChord = held;
			const auto encoder = *md::panelEncoderPressPacket(model, md::PanelEncoder::DataEntryA);
			encoderChord[encoder.row - 0x20] |= encoder.mask;
			require(capture.rows == encoderChord, "mouse encoder press added FUNCTION to the hold");
			mouse("encA", false, Rml::Input::KM_SHIFT | Rml::Input::KM_ALT);
			capture.drain();
			require(capture.rows == held, "mouse encoder release disturbed the hold");
			panel->modifierKeysChanged(juce::ModifierKeys());
			capture.drain();
			require(capture.rows == Rows{}, "Shift mouse combination left a stuck control");
		}

		// Six exact model-specific packets through the native listener, with and
		// without modifiers. Repeated keydown must not create repeated edges.
		for(int mods : std::array<int, 2>{0,
			juce::ModifierKeys::altModifier | juce::ModifierKeys::leftButtonModifier})
			for(size_t i = 0; i < keys.size(); ++i)
			{
				const char* ids[] = {"btLeft", "btRight", "btDown", "btUp", "btEnter", "btExit"};
				press(keys[i], mods);
				feedback(ids[i], true);
				require(capture.drain() == std::vector<md::PanelPacket>{expected[i]}, "wrong key mapping");
				press(keys[i], mods);
				require(capture.drain().empty(), "OS auto-repeat duplicated a press");
				// Synthetic key events do not alter native key state, so JUCE's
				// key-up callback should observe this key as released.
				require(peer->handleKeyUpOrDown(false), "key-up was not handled");
				feedback(ids[i], false);
				require(capture.drain() == std::vector<md::PanelPacket>{{expected[i].row, 0}},
					"key release missing");
			}

		// Mouse-held COPY/CLEAR/PASTE are real FUNCTION chords. Releasing either
		// input must preserve the other, even when it shares a scan row.
		for(const char* label : {"altCopy", "altClear", "altPaste"})
			for(bool mouseFirst : {false, true})
				for(size_t i = 0; i < keys.size(); ++i)
				{
					mouse(label, true);
					capture.drain();
					const auto chord = capture.rows;
					const auto function = *md::panelPacket(model, md::PanelControl::Function);
					require((chord[function.row - 0x20] & function.mask) != 0, "label did not hold FUNCTION");
					press(keys[i]);
					capture.drain();
					auto combined = chord;
					combined[expected[i].row - 0x20] |= expected[i].mask;
					require(capture.rows == combined, "keyboard broke a mouse chord");
					if(mouseFirst)
					{
						mouse(label, false);
						capture.drain();
						Rows held{};
						held[expected[i].row - 0x20] = expected[i].mask;
						require(capture.rows == held, "mouse-up released a held keyboard button");
						mdJucePlugin::EditorIdentityTestAccess::release(*editor, keys[i]);
					}
					else
					{
						mdJucePlugin::EditorIdentityTestAccess::release(*editor, keys[i]);
						capture.drain();
						require(capture.rows == chord, "key-up released a mouse chord");
						mouse(label, false);
					}
					capture.drain();
					require(capture.rows == Rows{}, "chord left a stuck button");
				}

		// Independent owners when mouse and keyboard hold the SAME button.
		for(bool mouseFirst : {false, true})
		{
			mouse("btUp", true);
			press(juce::KeyPress::upKey);
			capture.drain();
			if(mouseFirst) mouse("btUp", false);
			else mdJucePlugin::EditorIdentityTestAccess::release(*editor, juce::KeyPress::upKey);
			capture.drain();
			require(capture.rows[expected[3].row - 0x20] == expected[3].mask, "shared hold released early");
			if(mouseFirst) mdJucePlugin::EditorIdentityTestAccess::release(*editor, juce::KeyPress::upKey);
			else mouse("btUp", false);
			capture.drain();
			require(capture.rows == Rows{}, "shared hold stuck");
		}

		// Shift-latched FUNCTION and multiple simultaneous keyboard buttons.
		press(juce::KeyPress::upKey);
		capture.drain();
		const auto heldBeforeModifiers = capture.rows;
		panel->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
		panel->modifierKeysChanged(juce::ModifierKeys());
		capture.drain();
		require(capture.rows == heldBeforeModifiers, "modifier change released a keyboard button");
		mdJucePlugin::EditorIdentityTestAccess::release(*editor, juce::KeyPress::upKey);
		capture.drain();

		mouse("btFunction", true, Rml::Input::KM_SHIFT);
		mouse("btFunction", false, Rml::Input::KM_SHIFT);
		for(int key : keys) press(key, juce::ModifierKeys::shiftModifier);
		capture.drain();
		Rows chord{};
		const auto function = *md::panelPacket(model, md::PanelControl::Function);
		chord[function.row - 0x20] = function.mask;
		for(const auto packet : expected) chord[packet.row - 0x20] |= packet.mask;
		require(capture.rows == chord, "Shift-latched chord or simultaneous keys lost");
		mdJucePlugin::EditorIdentityTestAccess::loseFocus(*editor);
		capture.drain();
		require(capture.rows == Rows{}, "focus loss left buttons held");
		noKeyboardFeedback();

		press(juce::KeyPress::upKey);
		capture.drain();
		peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey));
		capture.drain();
		require(capture.rows == Rows{}, "Escape left a keyboard button held");
		noKeyboardFeedback();
		require(!editor->settingsOpened(), "cancelling a hold opened settings");

		const auto release = [&](int key)
		{
			mdJucePlugin::EditorIdentityTestAccess::release(*editor, key);
		};
		const auto checkKey = [&](int key, md::PanelPacket packet, const std::string& id, int mods = 0)
		{
			// Compare actual skin styles, including hover-specific rules, rather
			// than only testing a class name. Keyboard feedback needs no pointer.
			const int mouseMods = id.rfind("enc", 0) == 0 ? Rml::Input::KM_ALT : 0;
			mouse(id.c_str(), true, mouseMods);
			const auto mouseHeld = appearance(id);
			mouse(id.c_str(), false, mouseMods);
			// MM bank clicks intentionally latch until a trig or cancellation.
			mdJucePlugin::EditorIdentityTestAccess::loseFocus(*editor);
			capture.drain();
			require(capture.rows == Rows{}, "visual reference mouse press stuck");
			context.ProcessMouseMove(-1, -1, 0);
			const auto idle = appearance(id);
			press(key, mods);
			require(capture.drain() == std::vector<md::PanelPacket>{packet}, "wrong performance binding");
			feedback(id, true);
			require(appearance(id) == mouseHeld && appearance(id) != idle,
				"keyboard appearance differs from mouse hold or is invisible without hover");
			if(id == "btRec")
			{
				require(std::get<0>(appearance(id)) == Rml::Colourb(255, 224, 204), "RECORD press lost its contrasting face");
				// Computed colours alone miss decorators/shadows covering the face.
				// Render the real panel and sample the centre away from its border.
				juce::Image rendered;
				for(int frame = 0; frame < 3; ++frame)
				{
					juceRmlUi::RenderingTestAccess::update(*panel);
					rendered = juce::Image(juce::Image::ARGB, panel->getWidth(), panel->getHeight(), true);
					juce::Graphics graphics(rendered);
					panel->paint(graphics);
				}
				const auto offset = element(id)->GetAbsoluteOffset(Rml::BoxArea::Border);
				const auto size = element(id)->GetBox().GetSize(Rml::BoxArea::Border);
				const auto dimensions = context.GetDimensions();
				const auto face = rendered.getPixelAt(
					static_cast<int>((offset.x + size.x * 0.5f) * rendered.getWidth() / dimensions.x),
					static_cast<int>((offset.y + size.y * 0.5f) * rendered.getHeight() / dimensions.y));
				require(face.getRed() > 220 && face.getGreen() > 180 && face.getBlue() > 160,
					"rendered RECORD press is not visibly pale without hover");
			}
			if(id.rfind("trigKey", 0) == 0)
				require(std::get<0>(appearance(id)) == (model == md::MachineModel::Machinedrum
					? Rml::Colourb(215, 124, 67) : Rml::Colourb(201, 106, 64)), "model-specific trig colour was overridden");
			press(key, mods);
			require(capture.drain().empty(), "performance key repeated");
			release(key);
			feedback(id, false);
			require(appearance(id) == idle, "key release left a pressed appearance");
			require(capture.drain() == std::vector<md::PanelPacket>{{packet.row, 0}}, "wrong performance release");
		};
		constexpr char trigKeys[] = "12345678qwertyui";
		phase = "trig bindings";
		for(int i = 0; i < 16; ++i)
			checkKey(trigKeys[i], {static_cast<uint8_t>(0x20 + i / 8), static_cast<uint8_t>(1u << (i % 8))}, "trigKey" + std::to_string(i));
		struct ExpectedKey { int key; md::PanelPacket packet; const char* id = nullptr; };
#if defined(MD_KEYBOARD_TEST_MM)
		const ExpectedKey performance[] = {
			{'j', {0x24, 0x80}, "btRec"}, {'k', {0x25, 0x01}, "btPlay"}, {'l', {0x25, 0x02}, "btStop"},
			{'o', {0x23, 0x04}, "btKit"}, {'n', {0x22, 0x01}, "btScale"}, {'\\', {0x23, 0x01}, "btTempo"}, {'b', {0x24, 0x04}, "btBankGrp"},
			{'z', {0x24, 0x08}, "btBankA"}, {'x', {0x24, 0x10}, "btBankB"}, {'c', {0x24, 0x20}, "btBankC"}, {'v', {0x24, 0x40}, "btBankD"},
			{'p', {0x23, 0x08}, "btSongEnable"}, {'m', {0x22, 0x02}, "btTrigSelect"}, {'[', {0x25, 0x08}, "btDataPrev"}, {']', {0x25, 0x04}, "btDataNext"},
			{'a', {0x22, 0x80}, "btTrack1"}, {'s', {0x22, 0x40}, "btTrack2"}, {'d', {0x22, 0x20}, "btTrack3"},
			{'f', {0x22, 0x10}, "btTrack4"}, {'g', {0x22, 0x08}, "btTrack5"}, {'h', {0x22, 0x04}, "btTrack6"}};
		constexpr uint8_t encoderRow = 0x26;
#else
		const ExpectedKey performance[] = {
			{'j', {0x22, 0x02}, "btRec"}, {'k', {0x22, 0x04}, "btPlay"}, {'l', {0x22, 0x08}, "btStop"},
			{'o', {0x22, 0x40}, "btKit"}, {'n', {0x22, 0x80}, "btScale"}, {'\\', {0x22, 0x01}, "btTempo"}, {'b', {0x24, 0x04}, "btBankGrp"},
			{'z', {0x23, 0x01}, "btBankA"}, {'x', {0x23, 0x02}, "btBankB"}, {'c', {0x23, 0x04}, "btBankC"}, {'v', {0x23, 0x08}, "btBankD"},
			{'p', {0x22, 0x20}, "btPattern"}, {'m', {0x24, 0x01}, "btClassic"}, {']', {0x22, 0x10}, "btSynth"}};
		constexpr uint8_t encoderRow = 0x25;
#endif
		phase = "performance bindings";
		for(const auto& binding : performance) checkKey(binding.key, binding.packet, binding.id);
		for(int i = 0; i < 8; ++i)
			checkKey(juce::KeyPress::F1Key + i, {encoderRow, static_cast<uint8_t>(1u << i)}, std::string("enc") + static_cast<char>('A' + i));

		// RECORD must stay visibly held until both input owners release, in
		// either press/release order. The recording LED is independent of both.
		phase = "shared RECORD feedback";
		auto* recordLed = element(model == md::MachineModel::Machinedrum ? "ledRecord" : "mmRecordLed");
		for(bool ledOn : {false, true})
		for(bool mouseDownFirst : {false, true})
		for(bool mouseUpFirst : {false, true})
		{
			recordLed->SetClass("lit", ledOn);
			if(mouseDownFirst) mouse("btRec", true);
			press('j');
			if(!mouseDownFirst) mouse("btRec", true);
			const auto held = appearance("btRec");
			capture.drain();
			if(mouseUpFirst) mouse("btRec", false);
			else release('j');
			capture.drain();
			require(appearance("btRec") == held, "shared RECORD highlight released early");
			require(capture.rows[performance[0].packet.row - 0x20] == performance[0].packet.mask,
				"visual feedback blocked independent mouse/keyboard ownership");
			if(mouseUpFirst) release('j');
			else mouse("btRec", false);
			context.ProcessMouseMove(-1, -1, 0);
			capture.drain();
			require(appearance("btRec") != held && capture.rows == Rows{}, "shared RECORD feedback stuck");
			require(recordLed->IsClassSet("lit") == ledOn, "press feedback changed the recording LED");
		}
		recordLed->SetClass("lit", false);

		// FUNCTION is a key like any other: hold it and tap TEMPO. Releasing TEMPO keeps FUNCTION held,
		// in particular where MM sends both buttons on one row and MD on separate rows.
		phase = "tap tempo";
		Rows functionOnly{};
		functionOnly[function.row - 0x20] = function.mask;
		const auto tempo = *md::panelPacket(model, md::PanelControl::Tempo);
		auto tempoDown = tempo;
		tempoDown.mask |= functionOnly[tempo.row - 0x20];
		press(functionKey);
		feedback("btFunction", true);
		require(capture.drain() == std::vector<md::PanelPacket>{function}, "the FUNCTION key did not press FUNCTION");
		for(int tap = 0; tap < 4; ++tap)
		{
			press('\\');
			feedback("btTempo", true);
			require(capture.drain() == std::vector<md::PanelPacket>{tempoDown}, "a tap did not press TEMPO under FUNCTION");
			press('\\');
			require(capture.drain().empty(), "OS repeat generated an extra tempo tap");
			release('\\');
			feedback("btFunction", true);
			feedback("btTempo", false);
			require(capture.drain() == std::vector<md::PanelPacket>{{tempo.row, functionOnly[tempo.row - 0x20]}}
				&& capture.rows == functionOnly, "releasing TEMPO also dropped FUNCTION between beats");
		}
		release(functionKey);
		feedback("btFunction", false);
		require(capture.drain() == std::vector<md::PanelPacket>{{function.row, 0}}, "releasing the FUNCTION key did not end tap tempo");

		// Every bound control combines with a held FUNCTION key, in each release order, including
		// controls that share FUNCTION's row.
		phase = "FUNCTION chords";
		std::vector<ExpectedKey> buttons(std::begin(performance), std::end(performance));
		for(size_t i = 0; i < keys.size(); ++i) buttons.push_back({keys[i], expected[i]});
		for(int i = 0; i < 16; ++i)
			buttons.push_back({trigKeys[i], {static_cast<uint8_t>(0x20 + i / 8), static_cast<uint8_t>(1u << (i % 8))}});
		for(int i = 0; i < 8; ++i)
			buttons.push_back({juce::KeyPress::F1Key + i, {encoderRow, static_cast<uint8_t>(1u << i)}});
		for(bool functionUpFirst : {false, true})
		for(const auto& binding : buttons)
		{
			press(functionKey);
			require(capture.drain() == std::vector<md::PanelPacket>{function}, "FUNCTION key missing");
			press(binding.key);
			const auto events = capture.drain();
			auto expectedChord = functionOnly;
			const auto packet = binding.packet;
			expectedChord[packet.row - 0x20] |= packet.mask;
			require(events.size() == 1 && capture.rows == expectedChord, "a key did not combine with FUNCTION");
			press(binding.key);
			require(capture.drain().empty(), "chord auto-repeat duplicated a press");
			if(functionUpFirst)
			{
				release(functionKey);
				capture.drain();
				Rows targetOnly{};
				targetOnly[packet.row - 0x20] = packet.mask;
				require(capture.rows == targetOnly, "releasing FUNCTION released the target key");
				release(binding.key);
			}
			else
			{
				release(binding.key);
				capture.drain();
				require(capture.rows == functionOnly, "target release interrupted FUNCTION");
				release(functionKey);
			}
			capture.drain();
			require(capture.rows == Rows{}, "FUNCTION chord stuck");
		}

		// A held FUNCTION key ends with its key-up, a poll that finds it up, Escape or focus loss.
		// A Command or Control shortcut neither reaches the panel nor ends it.
		using Input = mdJucePlugin::EditorIdentityTestAccess;
		const auto holdFunction = [&]
		{
			press(functionKey);
			capture.drain();
			require(capture.rows == functionOnly, "test did not hold FUNCTION");
		};
		phase = "ending a held FUNCTION";
		for(const int reserved : {juce::ModifierKeys::ctrlModifier, juce::ModifierKeys::commandModifier})
		{
			holdFunction();
			require(!peer->handleKeyPress(juce::KeyPress('9', juce::ModifierKeys(reserved), 0)), "a host shortcut was consumed");
			require(!peer->handleKeyPress(juce::KeyPress('1', juce::ModifierKeys(reserved), 0)), "a bound key with Command or Control was consumed");
			capture.drain();
			require(capture.rows == functionOnly, "a host shortcut changed the held FUNCTION");
			release(functionKey);
			capture.drain();
		}
		holdFunction();
		// Synthetic key events never set native key state, so the poll sees the key up.
		require(Input::poll(*editor, 0), "poll missed the end of the FUNCTION hold");
		capture.drain();
		require(capture.rows == Rows{}, "reconciliation left FUNCTION held");
		for(bool escape : {false, true})
		{
			holdFunction();
			if(escape) press(juce::KeyPress::escapeKey);
			else Input::loseFocus(*editor);
			capture.drain();
			require(capture.rows == Rows{} && !editor->settingsOpened(), "cancelling FUNCTION left a hold or opened settings");
		}

		// Direct page shortcuts must never become FUNCTION+page (MD: LFO).
		// Cover a keyboard or mouse FUNCTION owner and a held page button.
		const auto pageControl = model == md::MachineModel::Machinedrum
			? md::PanelControl::SynthesisEffectsRouting : md::PanelControl::DataPageForward;
		const auto pagePacket = *md::panelPacket(model, pageControl);
		const char* pageButton = model == md::MachineModel::Machinedrum ? "btSynth" : "btDataNext";
		phase = "queued page shortcuts";
		for(int owner = 0; owner < 3; ++owner)
		{
			if(owner == 0) holdFunction();
			else mouse(owner == 1 ? "btFunction" : pageButton, true);
			capture.drain();
			Input::queue(*editor, pageControl);
			Input::tickQueue(*editor);
			require(capture.drain().empty(), "page shortcut collided with a held panel control");
			if(owner == 0) release(functionKey);
			else mouse(owner == 1 ? "btFunction" : pageButton, false);
			capture.drain();
			Input::tickQueue(*editor);
			require(capture.drain() == std::vector<md::PanelPacket>{pagePacket}, "page shortcut did not resume as a plain press");
			Input::loseFocus(*editor);
			capture.drain();
			Input::tickQueue(*editor);
			require(capture.drain().empty(), "cancelled page pulse resumed after focus loss");
		}
		Input::queue(*editor, pageControl);
		Input::tickQueue(*editor);
		require(capture.drain() == std::vector<md::PanelPacket>{pagePacket}, "first page pulse was not sent");
		// Without firmware the send is recorded but there is no FIFO to acknowledge
		// it. Advance to the queued up if the observed down is still awaiting a retry.
		Input::acknowledgeQueuedDown(*editor);
		mouse(pageButton, true);
		capture.drain();
		Input::tickQueue(*editor);
		require(capture.drain() == std::vector<md::PanelPacket>{pagePacket}, "queued page release cut off a real mouse hold");
		mouse(pageButton, false);
		Input::loseFocus(*editor);
		capture.drain();
		require(capture.rows == Rows{}, "cancelling overlapping page controls left a hold");

		// Mouse and keyboard FUNCTION/encoder owners release independently.
		phase = "shared FUNCTION and encoder";
		for(bool mouseFirst : {false, true})
		{
			mouse("btFunction", true);
			press(functionKey);
			capture.drain();
			if(mouseFirst) mouse("btFunction", false);
			else release(functionKey);
			capture.drain();
			require(capture.rows[function.row - 0x20] == function.mask, "shared FUNCTION released early");
			if(mouseFirst) release(functionKey);
			else mouse("btFunction", false);
			capture.drain();
			require(capture.rows == Rows{}, "shared FUNCTION stuck");

			mouse("encA", true, Rml::Input::KM_ALT);
			press(juce::KeyPress::F1Key);
			capture.drain();
			if(mouseFirst) mouse("encA", false);
			else release(juce::KeyPress::F1Key);
			capture.drain();
			require(capture.rows[encoderRow - 0x20] == 1, "shared encoder released early");
			if(mouseFirst) release(juce::KeyPress::F1Key);
			else mouse("encA", false);
			capture.drain();
			require(capture.rows == Rows{}, "shared encoder stuck");
		}

		// Shift is the mouse's (Shift-click latching): a bound key held with Shift is the same key.
		phase = "Shift with a bound key";
		panel->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
		press('k', juce::ModifierKeys::shiftModifier);
		capture.drain();
		Rows playOnly{};
		const auto play = *md::panelPacket(model, md::PanelControl::Play);
		playOnly[play.row - 0x20] = play.mask;
		require(capture.rows == playOnly, "Shift added FUNCTION or lost the key");
		panel->modifierKeysChanged(juce::ModifierKeys());
		capture.drain();
		require(capture.rows == playOnly, "releasing Shift released a held key");
		release('k');
		capture.drain();
		require(capture.rows == Rows{}, "Shift with a bound key left a hold");

		// Mouse-latched MM banks still finish after a keyboard trig selection.
#if defined(MD_KEYBOARD_TEST_MM)
		panel->modifierKeysChanged(juce::ModifierKeys(juce::ModifierKeys::shiftModifier));
		mouse("btBankA", true, Rml::Input::KM_SHIFT);
		mouse("btBankA", false, Rml::Input::KM_SHIFT);
		press('1', juce::ModifierKeys::shiftModifier);
		capture.drain();
		Rows bankAndTrig{};
		bankAndTrig[4] = 0x08;
		bankAndTrig[0] = 1;
		require(capture.rows == bankAndTrig, "mouse bank + keyboard trig added FUNCTION");
		release('1');
		capture.drain();
		require(capture.rows == Rows{}, "keyboard trig did not release mouse bank latch");
		panel->modifierKeysChanged(juce::ModifierKeys());
#endif
		// Desktop/DAW shortcuts are not new panel bindings.
		for(int key : {'1', '2', '3', '4', '5', '6', '7', '8', 'Q', 'J'})
			for(int mods : {juce::ModifierKeys::ctrlModifier, juce::ModifierKeys::commandModifier})
			{
				peer->handleKeyPress(juce::KeyPress(key, juce::ModifierKeys(mods), 0));
				require(capture.drain().empty(), "host shortcut reached the machine");
				noKeyboardFeedback();
			}
		// Rml popup focus and a native modal component must keep their keys.
		// With nothing held or open, Escape stays unhandled and goes to the host, which may use it to
		// close the plug-in window.
		require(!peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)), "idle Escape was taken from the host");
		require(!editor->settingsOpened(), "idle Escape opened settings");
		editor->showSettings(true);
		require(editor->settingsOpened(), "settings did not open");
		peer->handleKeyPress(juce::KeyPress('1'));
		require(capture.drain().empty(), "settings key reached the machine");
		noKeyboardFeedback();
		peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey));
		require(!editor->settingsOpened(), "Escape did not close settings");
		auto* popup = context.CreateDocument();
		popup->Show(Rml::ModalFlag::Modal, Rml::FocusFlag::Document);
		peer->handleKeyPress(juce::KeyPress('1'));
		require(capture.drain().empty(), "popup key reached the machine");
		noKeyboardFeedback();
		popup->Close();
		editor->getDocument()->Focus();
		juce::Component modal;
		modal.enterModalState(false);
		peer->handleKeyPress(juce::KeyPress('J'));
		require(capture.drain().empty(), "modal key reached the machine");
		noKeyboardFeedback();
		modal.exitModalState(0);
		// Focus loss also clears new held controls and encoders.
		phase = "focus loss after closing dialogs";
		for(int key : {'1', 'Q', 'Z', 'K'}) press(key);
		press(juce::KeyPress::F1Key);
		capture.drain();
		mdJucePlugin::EditorIdentityTestAccess::loseFocus(*editor);
		capture.drain();
		require(capture.rows == Rows{}, "focus loss left a performance key held");
		noKeyboardFeedback();

		// An unbound key must not send a machine event.
		for(int mods : {0, static_cast<int>(juce::ModifierKeys::shiftModifier)})
		{
			panel->modifierKeysChanged(juce::ModifierKeys(mods));
			peer->handleKeyPress(juce::KeyPress('9', juce::ModifierKeys(mods), 0));
			require(capture.drain().empty(), "unbound key reached machine");
			noKeyboardFeedback();
		}
		panel->modifierKeysChanged(juce::ModifierKeys());
		// Learn takes the next key, ahead of the settings page, and moves it to the control.
		phase = "learn";
		const auto stopTarget = Target::button(md::PanelControl::Stop);
		const auto kitTarget = Target::button(md::PanelControl::Kit);
		const auto stop = *md::panelPacket(model, md::PanelControl::Stop);
		editor->showSettings(true);
		require(editor->settingsOpened(), "settings did not open for learning");
		{
			auto* const switchLabel = editor->getDocument()->GetElementById("computerKeyboardSwitchLabel");
			require(switchLabel && switchLabel->GetInnerRML() == "Use the computer keyboard in plug-ins",
				"the Computer Keyboard settings page was not built");
		}
		keyMap.beginLearn(stopTarget);
		require(peer->handleKeyPress(juce::KeyPress('9', juce::ModifierKeys(), 0)), "learn did not take the key");
		require(!keyMap.isLearning() && keyMap.find('9', -1) == stopTarget && !keyMap.find('L', -1),
			"learn did not move STOP to 9");
		require(keyMap.getTable()[stopTarget].label == "9", "learn did not keep the key's name");
		require(capture.drain().empty(), "learning pressed a panel button");
		require(editor->settingsOpened(), "the learned key reached the settings page");
		// Escape cancels learning and leaves the page open; Command shortcuts stay with the system.
		keyMap.beginLearn(kitTarget);
		// (Command+minus itself may be taken further up, as a zoom shortcut.)
		peer->handleKeyPress(juce::KeyPress('-', juce::ModifierKeys(juce::ModifierKeys::commandModifier), 0));
		require(keyMap.isLearning() && !keyMap.find('-', -1), "learn took a Command shortcut");
		require(peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey)), "Escape did not cancel learning");
		require(!keyMap.isLearning() && editor->settingsOpened(), "Escape closed the page or left learning on");
		require(keyMap.find('O', -1) == kitTarget && !keyMap.find('-', -1), "a cancelled learn changed a binding");
		// With the page open a key shows what it does, and reaches nothing.
		peer->handleKeyPress(juce::KeyPress('9', juce::ModifierKeys(), 0));
		require(keyMap.getLastKey() == "9: Stop", "the page did not show what the key does");
		peer->handleKeyPress(juce::KeyPress('0', juce::ModifierKeys(), 0));
		require(keyMap.getLastKey() == "0: not bound", "the page did not show an unbound key");
		require(capture.drain().empty(), "a key on the settings page reached the machine");
		peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey));
		require(!editor->settingsOpened(), "Escape did not close settings after learning");
		press('9');
		require(capture.drain() == std::vector<md::PanelPacket>{stop}, "the learned key did not press STOP");
		release('9');
		capture.drain();
		require(!peer->handleKeyPress(juce::KeyPress('L', juce::ModifierKeys(), 0)), "the old key still pressed STOP");
		require(capture.drain().empty(), "the old key reached the machine");

		// Switched off, as in a plug-in by default: the host gets the keys and the panel sees nothing.
		// Keys can still be learned.
		phase = "keyboard switched off";
		capture.drain();
		processor.getConfig().setValue(mdJucePlugin::computerKeyboard::pluginConfigKey, false);
		editor->applyComputerKeyboard();
		require(!peer->handleKeyPress(juce::KeyPress('1', juce::ModifierKeys(), 0)),
			"a switched-off keyboard still consumed a trig key");
		require(!peer->handleKeyPress(juce::KeyPress('k', juce::ModifierKeys(), 0)),
			"a switched-off keyboard still consumed PLAY");
		require(capture.drain().empty(), "a switched-off keyboard still pressed a panel button");
		noKeyboardFeedback();
		editor->showSettings(true);
		keyMap.beginLearn(kitTarget);
		require(peer->handleKeyPress(juce::KeyPress('-', juce::ModifierKeys(), 0)) && keyMap.find('-', -1) == kitTarget,
			"learning did not work while switched off");
		peer->handleKeyPress(juce::KeyPress('-', juce::ModifierKeys(), 0));
		require(keyMap.getLastKey() == "-: Kit (the computer keyboard is switched off here)",
			"the page did not say the keyboard is off");
		peer->handleKeyPress(juce::KeyPress(juce::KeyPress::escapeKey));
		require(!peer->handleKeyPress(juce::KeyPress('-', juce::ModifierKeys(), 0)), "a key learned while off was consumed");
		require(capture.drain().empty(), "a key learned while off reached the machine");

		processor.getConfig().setValue(mdJucePlugin::computerKeyboard::pluginConfigKey, true);
		editor->applyComputerKeyboard();
		// Real AppKit key events last: afterwards synthetic presses carry the last native key code.
#if JUCE_MAC
		phase = "native trig hold with presentation polling";
		const auto nativeKey = [&](unsigned short code, char character, bool down, bool repeat = false)
		{
			mdJucePlugin::sendTestPanelKey(peer->getNativeHandle(), code, character, down, repeat);
		};
		const auto poll = [&] { mdJucePlugin::EditorIdentityTestAccess::poll(*editor, 0); };
		const auto expectPackets = [&](std::initializer_list<md::PanelPacket> packets, const char* message)
		{
			require(capture.drain() == std::vector<md::PanelPacket>(packets), message);
		};

		nativeKey(18, '1', true); // macOS virtual key for the number-row 1.
		expectPackets({{0x20, 0x01}}, "native trig press did not reach the panel");
		feedback("trigKey0", true);
		poll();
		expectPackets({}, "presentation poll released a native trig before key-up");
		nativeKey(18, '1', true, true);
		poll();
		expectPackets({}, "AppKit auto-repeat produced another trig edge");
		feedback("trigKey0", true);
		nativeKey(19, '2', true);
		expectPackets({{0x20, 0x03}}, "two native trigs were not held together");
		nativeKey(18, '!', false); // The release may have a different character after Shift.
		expectPackets({{0x20, 0x02}}, "native key-up released the wrong trig(s)");
		feedback("trigKey0", false);
		feedback("trigKey1", true);
		nativeKey(19, '2', false);
		expectPackets({{0x20, 0}}, "the last native trig did not release");
		noKeyboardFeedback();

		nativeKey(18, '1', true);
		expectPackets({{0x20, 0x01}}, "a new native key-down did not retrigger the panel");
		nativeKey(53, '\x1b', true); // Escape cancels the hold before the physical key-up.
		expectPackets({{0x20, 0}}, "Escape did not cancel the native trig hold");
		nativeKey(18, '1', true, true);
		poll();
		expectPackets({}, "AppKit auto-repeat restarted a cancelled hold");
		noKeyboardFeedback();
		nativeKey(18, '1', false);
		nativeKey(53, '\x1b', false);

		// Command+Left stays with the system although Left is bound. On macOS JUCE also simulates a
		// release inside a Command key-down callback; nothing may be left held by it.
		mdJucePlugin::sendTestPanelKey(peer->getNativeHandle(), 123, juce::KeyPress::leftKey, true, false, true);
		expectPackets({}, "Command+Left reached the panel");
		noKeyboardFeedback();
#endif

		// With nothing bound, no key is taken.
		phase = "empty map";
		keyMap.clearAll();
		for(int key : {int('1'), int('Q'), int('9'), int('K'), functionKey})
			require(!peer->handleKeyPress(juce::KeyPress(key, juce::ModifierKeys(), 0)), "an empty map took a key");
		require(capture.drain().empty(), "an empty map pressed a panel button");
		noKeyboardFeedback();

		panel->removeFromDesktop();
		std::puts("Learned panel keys, visual feedback, mouse chords, repeat, focus release and Learn passed.");
		return 0;
	}
	catch(const std::exception& error)
	{
		std::fprintf(stderr, "%s\n", error.what());
		return 1;
	}
}
