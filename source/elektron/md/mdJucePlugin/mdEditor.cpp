#include "mdEditor.h"

#include "mdComputerKeyboard.h"
#include "mdController.h"
#include "mdPanelAffordances.h"
#include "mdPluginProcessor.h"
#include "mdSettingsAudioInput.h"
#include "mdSettingsKeyboard.h"
#include "mdSettingsPanelFeel.h"
#include "mdSettingsPanelMidi.h"
#include "mdPixelPerfectPanel.h"
#include "mdLcdViewport.h"

#include "jucePluginEditorLib/pluginProcessor.h"
#include "jucePluginEditorLib/fileChooserFlow.h"

#include "juceUiLib/messageBox.h"

#include "mdLib/mddevice.h"
#include "mdLib/mdhardware.h"
#include "mdLib/mdfrontpanel.h"
#include "mdLib/mdmidiprotocol.h"
#include "mdLib/mdpanel.h"
#include "mdLib/mdromloader.h"
#include "mdLib/mdstate.h"

#include "synthLib/plugin.h"

#include "baseLib/filesystem.h"

#include "juceRmlUi/rmlElemCanvas.h"
#include "juceRmlUi/rmlElemButton.h"
#include "juceRmlUi/rmlElemComboBox.h"
#include "juceRmlUi/rmlElemKnob.h"
#include "juceRmlUi/rmlEventListener.h"
#include "juceRmlUi/rmlHelper.h"
#include "juceRmlUi/juceRmlComponent.h"

#include "RmlUi/Core/Element.h"
#include "RmlUi/Core/ElementDocument.h"
#include "RmlUi/Core/Context.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace mdJucePlugin
{
#if JUCE_MAC
	int currentPanelNativeKeyCode(bool _keyPress, bool* _repeat = nullptr);
#endif
	namespace
	{
		// The two machines use the same framebuffer geometry but different physical
		// displays, both positive: lit red/orange backlight with dark pixels on the
		// Machinedrum, pale green-grey with dark pixels on the Monomachine. "Off" is
		// therefore the bright backlight and "on" the dark set pixel.
		constexpr uint32_t g_mdLcdOff = 0xffe0472b;
		constexpr uint32_t g_mdLcdOn  = 0xff38100a;
		constexpr uint32_t g_mmLcdOff = 0xffb9c8b2;
		constexpr uint32_t g_mmLcdOn  = 0xff1a2b1e;

		// A skin button bound to a logical control. The packet is selected using the
		// actual device model when the editor is created.
		struct PanelButton
		{
			const char* id;
			md::PanelControl control;
		};

		// The key as JUCE names it without modifiers, for the settings page: "Q", "Spacebar", "F1".
		std::string computerKeyLabel(const int _keyCode)
		{
			auto text = juce::KeyPress(_keyCode).getTextDescription().toStdString();
			if(!text.empty() && text[0] >= 'a' && text[0] <= 'z')
				text[0] = static_cast<char>(text[0] - 'a' + 'A');
			return text.empty() ? "key " + std::to_string(_keyCode) : text;
		}

		bool lcdChanged(const md::FrontPanel& _a, const md::FrontPanel& _b)
		{
			for(uint32_t half = 0; half < 2; ++half)
			{
				for(uint32_t page = 0; page < 8; ++page)
				{
					for(uint32_t column = 0; column < 64; ++column)
					{
						if(_a.getLcdVram(half, page, column) != _b.getLcdVram(half, page, column))
							return true;
					}
				}
			}
			return false;
		}

		constexpr bool isTrigger(const md::PanelControl _control)
		{
			return _control >= md::PanelControl::Trigger1 && _control <= md::PanelControl::Trigger16;
		}

		// Arbitrary endless-knob value range; only per-move deltas are used.
		constexpr float g_encoderRange = 100.0f;
		constexpr int g_encoderBurstCap = 8;	// max ±1 events emitted per Change
		constexpr int g_presentationTimerId = 1;
		constexpr int g_panelTimerId = 2;
		constexpr int g_presentationTimerIntervalMilliseconds = 16;
		constexpr int g_panelTimerIntervalMilliseconds = 33;
		constexpr size_t g_ledTransitionBatchSize = 256;

		constexpr const char* g_encoderIds[] = {"encA", "encB", "encC", "encD", "encE", "encF", "encG", "encH"};

		constexpr PanelButton g_panelButtons[] =
		{
			{ "trigKey0", md::PanelControl::Trigger1 }, { "trigKey1", md::PanelControl::Trigger2 },
			{ "trigKey2", md::PanelControl::Trigger3 }, { "trigKey3", md::PanelControl::Trigger4 },
			{ "trigKey4", md::PanelControl::Trigger5 }, { "trigKey5", md::PanelControl::Trigger6 },
			{ "trigKey6", md::PanelControl::Trigger7 }, { "trigKey7", md::PanelControl::Trigger8 },
			{ "trigKey8", md::PanelControl::Trigger9 }, { "trigKey9", md::PanelControl::Trigger10 },
			{ "trigKey10", md::PanelControl::Trigger11 }, { "trigKey11", md::PanelControl::Trigger12 },
			{ "trigKey12", md::PanelControl::Trigger13 }, { "trigKey13", md::PanelControl::Trigger14 },
			{ "trigKey14", md::PanelControl::Trigger15 }, { "trigKey15", md::PanelControl::Trigger16 },
			{ "btTempo", md::PanelControl::Tempo },
			{ "btRec", md::PanelControl::Record },
			{ "btPlay", md::PanelControl::Play },
			{ "btStop", md::PanelControl::Stop },
			{ "btSynth", md::PanelControl::SynthesisEffectsRouting },
			{ "btPattern", md::PanelControl::PatternSong },
			{ "btKit", md::PanelControl::Kit },
			{ "btScale", md::PanelControl::Scale },
			{ "btExit", md::PanelControl::Exit },
			{ "btLeft", md::PanelControl::Left },
			{ "btDown", md::PanelControl::Down },
			{ "btRight", md::PanelControl::Right },
			{ "btClassic", md::PanelControl::ClassicExtended },
			{ "btFunction", md::PanelControl::Function },
			{ "btBankGrp", md::PanelControl::BankGroup },
			{ "btEnter", md::PanelControl::Enter },
			{ "btUp", md::PanelControl::Up },
			{ "btTrigSelect", md::PanelControl::TrigSelect },
			{ "btSongEnable", md::PanelControl::SongEnable },
			{ "btDataNext", md::PanelControl::DataPageForward },
			{ "btDataPrev", md::PanelControl::DataPageBackward },
			{ "btBankA", md::PanelControl::BankA },
			{ "btBankB", md::PanelControl::BankB },
			{ "btBankC", md::PanelControl::BankC },
			{ "btBankD", md::PanelControl::BankD },
			{ "btTrack1", md::PanelControl::Track1 },
			{ "btTrack2", md::PanelControl::Track2 },
			{ "btTrack3", md::PanelControl::Track3 },
			{ "btTrack4", md::PanelControl::Track4 },
			{ "btTrack5", md::PanelControl::Track5 },
			{ "btTrack6", md::PanelControl::Track6 },
		};
		// The panel element a held key lights up: the same model-specific packet/element bindings as the mouse.
		std::string keyboardFeedbackId(const md::MachineModel _model, const md::PanelPacket& _packet)
		{
			for(const auto& button : g_panelButtons)
				if(md::panelPacket(_model, button.control) == _packet) return button.id;
			for(size_t i = 0; i < std::size(g_encoderIds); ++i)
				if(md::panelEncoderPressPacket(_model, static_cast<md::PanelEncoder>(i)) == _packet)
					return g_encoderIds[i];
			return {};
		}

	}

	Editor::Editor(jucePluginEditorLib::Processor& _processor, const jucePluginEditorLib::Skin& _skin)
		: jucePluginEditorLib::Editor(_processor, _skin)
		, m_controller(dynamic_cast<Controller&>(_processor.getController()))
		, m_model(dynamic_cast<const AudioPluginAudioProcessor&>(_processor).getModel())
		, m_panelRows(dynamic_cast<AudioPluginAudioProcessor&>(_processor).getPanelRows()
			.port(md::PanelInputSource::Mouse))
		, m_keyboardPanelRows(dynamic_cast<AudioPluginAudioProcessor&>(_processor).getPanelRows()
			.port(md::PanelInputSource::Keyboard))
		, m_navigationRows(dynamic_cast<AudioPluginAudioProcessor&>(_processor).getPanelRows()
			.port(md::PanelInputSource::Navigation))
	{
		juce::Desktop::getInstance().addFocusChangeListener(this);
	}

	Editor::~Editor()
	{
		// Detach panel MIDI first: its handler calls back into this editor. Panel
		// MIDI itself belongs to the processor and keeps working without us.
		getPanelMidiService().getDriver().setEncoderTurnedHandler({});
		if(auto* const panel = getRmlComponent())
			panel->removeKeyListener(this);
		juce::Desktop::getInstance().removeFocusChangeListener(this);
		cancelPanelInputGestures();
		stopTimer(g_presentationTimerId);
		stopTimer(g_panelTimerId);
	}

	std::shared_ptr<md::FrontPanelPublisher> Editor::getFrontPanelPublisher() const
	{
		return getProcessor().getPlugin().withDeviceLocked(
			[](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device ? device->getFrontPanelPublisher()
					: std::shared_ptr<md::FrontPanelPublisher>{};
			});
	}

	bool Editor::sendPanelEvent(const uint8_t _command, const uint8_t _argument) const
	{
		return dynamic_cast<AudioPluginAudioProcessor&>(getProcessor()).sendPanelEvent(_command, _argument);
	}

	bool Editor::refreshFrontPanelState(const double _nowMilliseconds)
	{
		auto publisher = getFrontPanelPublisher();
		if(!publisher)
			return false;
		const auto presentationBeforeDrain = m_ledPresentation;
		const bool ledsChangedBeforeDrain = m_ledsChanged;

		std::array<md::FrontPanelLedTransition, g_ledTransitionBatchSize> transitions;
		const auto drainTransitions = [&](const uint64_t _afterSequence = 0)
		{
			constexpr size_t maxBatches =
				(md::FrontPanelPublisher::g_ledTransitionCapacity
					+ g_ledTransitionBatchSize - 1) / g_ledTransitionBatchSize;
			for(size_t batch = 0; batch < maxBatches; ++batch)
			{
				const auto count = publisher->drainLedTransitions(
					transitions.data(), transitions.size());
				for(size_t i = 0; i < count; ++i)
					if(transitions[i].sequence > _afterSequence)
						m_ledPresentation.apply(transitions[i], _nowMilliseconds);
				if(count < transitions.size())
					break;
			}
		};

		auto status = publisher->getLedTransitionStatus();
		if(!m_ledTransitionStatusValid
			|| status.epoch != m_ledTransitionStatus.epoch
			|| status.dropped != m_ledTransitionStatus.dropped)
		{
			m_ledResyncPending = true;
			m_ledResyncSequence = std::max(
				m_ledResyncSequence, status.producedSequence);
		}

		auto published = publisher->readPublishedState();
		m_lcdChanged = !m_frontPanelSnapshotValid
			|| lcdChanged(m_frontPanelSnapshot, published.panel);
		m_lcdInteractionInputChanged = !m_frontPanelSnapshotValid || m_lcdChanged
			|| lcdInteraction::classificationLedsChanged(
				m_frontPanelSnapshot, published.panel, getModel());
		m_frontPanelSnapshot = std::move(published.panel);

		if(m_ledResyncPending && published.ledSequence >= m_ledResyncSequence)
		{
			m_ledPresentation.reset(m_frontPanelSnapshot);
			m_ledsChanged = true;
			m_ledResyncPending = false;
			drainTransitions(published.ledSequence);
		}
		else if(!m_ledResyncPending)
		{
			drainTransitions();
		}

		const auto finalStatus = publisher->getLedTransitionStatus();
		if(finalStatus.epoch != status.epoch
			|| finalStatus.dropped != status.dropped)
		{
			m_ledPresentation = presentationBeforeDrain;
			m_ledsChanged = ledsChangedBeforeDrain;
			m_ledResyncPending = true;
			m_ledResyncSequence = std::max(
				m_ledResyncSequence, finalStatus.producedSequence);
		}
		m_ledTransitionStatus = finalStatus;
		m_ledTransitionStatusValid = true;
		m_ledsChanged = m_ledPresentation.advance(_nowMilliseconds)
			|| m_ledsChanged;
		return true;
	}

	md::MachineModel Editor::getModel() const
	{
		return m_model;
	}

	void Editor::create()
	{
		jucePluginEditorLib::Editor::create();
		applyComputerKeyboard();
		if(auto* const panel = getRmlComponent())
			panel->addKeyListener(this);

		if(auto* romSelector = findChild<juceRmlUi::ElemComboBox>("RomSelector", false))
		{
			const auto rom = md::RomLoader::findROM(getModel());

			if(rom.isValid())
				romSelector->addOption(baseLib::filesystem::getFilenameWithoutPath(rom.getFilename()));
			else
				romSelector->addOption("<No ROM found>");

			romSelector->setValue(0);
			romSelector->SetProperty(Rml::PropertyId::PointerEvents, Rml::Style::PointerEvents::None);
		}

		createLcd();
		createButtons();
		createEncoders();
		createMasterVolume();
		applyPanelSpeeds();
		createLeds();
		createPanelAffordances();
		applyPixelPerfectPanel();
		createPanelMidi();
		createSequencerView();

		// A transfer belongs to the emulated machine, not the lifetime of one
		// editor window. Reattach progress monitoring after a reopen, or reclaim a
		// file buffer whose terminal transition happened while no editor existed.
		const auto progress = getUserSysexProgress();
		if(progress && (progress->state == md::MidiSysexTransferState::Queued
			|| progress->state == md::MidiSysexTransferState::NegotiatingTurbo
			|| progress->state == md::MidiSysexTransferState::WaitingForDevice
			|| progress->state == md::MidiSysexTransferState::Retrying
			|| progress->state == md::MidiSysexTransferState::WaitingForReceiveMode
			|| progress->state == md::MidiSysexTransferState::Sending
			|| progress->state == md::MidiSysexTransferState::Cancelling))
		{
			m_sysexTransferWasActive = true;
			m_sysexMonitoredTicket = progress->ticket;
			m_sysexLastState = progress->state;
			m_sysexLastSent = progress->sent;
			m_sysexLastAdvanceMilliseconds = juce::Time::getMillisecondCounterHiRes();
		}
		else if(progress && (progress->state == md::MidiSysexTransferState::Complete
			|| progress->state == md::MidiSysexTransferState::Cancelled
			|| progress->state == md::MidiSysexTransferState::Failed))
		{
			std::vector<uint8_t> retiredPayload;
			(void)getProcessor().getPlugin().withDeviceLocked(
				[&](synthLib::Device* const _device)
				{
					auto* const device = dynamic_cast<md::Device*>(_device);
					return device && device->retireUserSysexImport(progress->ticket, retiredPayload);
				});
		}
	}

	std::shared_ptr<md::RamBridge> Editor::getRamBridge() const
	{
		return getProcessor().getPlugin().withDeviceLocked(
			[](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device ? device->getRamBridge() : std::shared_ptr<md::RamBridge>{};
			});
	}

	void Editor::createSequencerView()
	{
		auto* const rml = getRmlComponent();
		auto* const document = rml ? rml->getDocument() : nullptr;
		if(!document)
			return;
		m_sequencerView = std::make_unique<SequencerView>(getModel(), *document,
			[this](const md::PanelControl _control, const bool _down)
			{
				if(const auto packet = md::panelPacket(getModel(), _control))
					(void)sendPanelEvent(packet->row, _down ? packet->mask : uint8_t{0});
			},
			[this]
			{
				setSequencerViewOpen(false);
			},
			[this]
			{
				setSequencerViewOpen(true);
			},
			[this](const int _track, const int _param, const int _value)
			{
				// Through the plugin's parameter, as a knob turned on the panel: the firmware takes it as such, and the
				// host's automation follows.
				const auto& descriptions = m_controller.getParameterDescriptions().getDescriptions();
				for(uint32_t i = 0; i < descriptions.size(); ++i)
				{
					const auto& d = descriptions[i];
					if(d.page != _param / 8 || d.index != _param % 8)
						continue;
					if(auto* p = m_controller.getParameter(i, static_cast<uint8_t>(_track)))
						p->setUnnormalizedValueNotifyingHost(_value, pluginLib::Parameter::Origin::Ui);
					return;
				}
			},
			[this](const int _track, const bool _muted)
			{
				return m_controller.sendTrackMute(_track, _muted);
			});
		m_sequencerView->setSelectPattern([this](const int _pattern)
		{
			m_controller.selectPattern(_pattern);
		});
		m_sequencerView->setSetTempo([this](const int _bpmTimes24)
		{
			m_controller.setTempo(_bpmTimes24);
		});
		m_sequencerView->setAssignMachine([this](const int _track, const int _machine)
		{
			m_controller.assignMachine(_track, _machine);
		});
		m_sequencerView->setSendKit([this](const std::vector<SequencerModel::KitSet>& _sets)
		{
			std::vector<md::automation::ParameterChange> values;
			for(const auto& s : _sets)
			{
				if(s.track < 0)
					m_controller.sendEffect(s.param, s.value);
				else if(s.param >= SequencerModel::g_lfoSetting)
					m_controller.sendLfo(s.track, s.param - SequencerModel::g_lfoSetting, s.value);
				else
					values.push_back({static_cast<uint8_t>(s.param / 8), static_cast<uint8_t>(s.track),
						static_cast<uint8_t>(s.param % 8), static_cast<uint8_t>(s.value)});
			}
			m_controller.sendKitParameters(values);
		},
		[this](const md::RamKitView& _kit)
		{
			const auto mm = getModel() == md::MachineModel::Monomachine;
			std::vector<md::automation::ParameterChange> values;
			for(uint8_t t = 0; t < (mm ? 6 : 16); ++t)
				for(uint8_t p = 0; p < (mm ? 56 : 24); ++p)
					if(const auto value = _kit.params[t][p]; value <= 127)
						values.push_back({static_cast<uint8_t>(p / 8), t, static_cast<uint8_t>(p % 8), value});
			m_controller.followKitParameters(values);
		});
		m_sequencerView->setAutoSaveKit(getProcessor().getConfig().getBoolValue("sequencerAutoSaveKit", false),
			[this](const bool _on)
		{
			getProcessor().getConfig().setValue("sequencerAutoSaveKit", _on);
		});
		// A board opened again in the same session shows what it showed.
		auto& processor = dynamic_cast<AudioPluginAudioProcessor&>(getProcessor());
		m_boardTracksLoads = processor.boardTracksLoads();
		m_sequencerView->loadTracks(processor.getBoardTracks());
		m_boardTracksRevision = m_sequencerView->tracksRevision();
	}

	void Editor::serviceBoardTracks()
	{
		if(!m_sequencerView)
			return;
		auto& processor = dynamic_cast<AudioPluginAudioProcessor&>(getProcessor());
		if(const auto loads = processor.boardTracksLoads(); loads != m_boardTracksLoads)
		{
			m_boardTracksLoads = loads;
			m_sequencerView->loadTracks(processor.getBoardTracks());
			m_boardTracksRevision = m_sequencerView->tracksRevision();
		}
		else if(m_sequencerView->tracksRevision() != m_boardTracksRevision)
		{
			m_boardTracksRevision = m_sequencerView->tracksRevision();
			processor.setBoardTracks(m_sequencerView->saveTracks());
		}
	}

	bool Editor::isSequencerViewAvailable() const
	{
		const auto bridge = getRamBridge();
		return m_sequencerView && bridge && bridge->isAvailable();
	}

	bool Editor::isSequencerViewOpen() const
	{
		return m_sequencerView && m_sequencerView->isOpen();
	}

	void Editor::setSequencerViewOpen(const bool _open)
	{
		getProcessor().getConfig().setValue("sequencerViewOpen", _open);
		if(m_sequencerView && (!_open || isSequencerViewAvailable()))
			m_sequencerView->setOpen(_open);
	}

	void Editor::createLcd()
	{
		auto* lcdArea = findChild("lcdArea", false);

		if(!lcdArea)
			return;

		// Before the canvas exists, so paintLcd (render thread) only ever sees the final values.
		readLcdColours(*lcdArea);
		m_lcdCanvas = juceRmlUi::ElemCanvas::create(lcdArea);
		m_lcdCanvas->setClearEveryFrame(true);
		m_lcdCanvas->SetProperty(Rml::PropertyId::Drag, Rml::Style::Drag::Drag);
		m_lcdCanvas->setRepaintGraphicsCallback([this](const juce::Image& _image, juce::Graphics& _g)
		{
			paintLcd(_image, _g);
		});
		juceRmlUi::EventListener::Add(m_lcdCanvas, Rml::EventId::Mousemove,
			[this](Rml::Event& _event) { updateLcdHover(_event); });
		juceRmlUi::EventListener::Add(m_lcdCanvas, Rml::EventId::Mouseout,
			[this](Rml::Event&) { clearLcdHover(); });
		juceRmlUi::EventListener::Add(m_lcdCanvas, Rml::EventId::Mousedown,
			[this](Rml::Event& _event)
			{
				if(juceRmlUi::helper::getMouseButton(_event) != juceRmlUi::MouseButton::Left
					|| juceRmlUi::helper::isContextMenu(_event) || !m_lcdInteractionState)
					return;
				const auto target = lcdTargetAt(_event);
				if(!target)
					return;
				const auto mouse = juceRmlUi::helper::getMousePos(_event);
				(void)m_lcdDragGesture.begin(*m_lcdInteractionState, *target,
					mouse.x, mouse.y);
				// RmlUi arms its drag source only after mousedown propagation completes.
				// Stopping this event prevents every subsequent Drag event.
			});
		juceRmlUi::EventListener::Add(m_lcdCanvas, Rml::EventId::Drag,
			[this](Rml::Event& _event)
			{
				if(!m_lcdDragGesture.active() || !m_lcdInteractionState)
				{
					cancelLcdGesture();
					return;
				}
				const auto mouse = juceRmlUi::helper::getMousePos(_event);
				const auto percent = getProcessor().getConfig().getIntValue(
					"panelEncoderSpeedPercent", 100);
				const auto base = getModel() == md::MachineModel::Monomachine ? 150.0 : 120.0;
				const auto modifier = juceRmlUi::helper::getKeyModCommand(_event)
					? lcdInteraction::commandFineScale : 1.0;
				const auto steps = m_lcdDragGesture.drag(*m_lcdInteractionState,
					mouse.x, mouse.y,
					std::max(1, percent) / base * modifier, g_encoderBurstCap);
				if(const auto encoder = m_lcdDragGesture.encoder(); encoder && steps != 0)
					emitEncoderSteps(static_cast<md::PanelEncoder>(
						static_cast<unsigned>(md::PanelEncoder::DataEntryA) + *encoder), steps);
				_event.StopPropagation();
			});
		juceRmlUi::EventListener::Add(m_lcdCanvas, Rml::EventId::Mousescroll,
			[this](Rml::Event& _event)
			{
				const auto target = lcdTargetAt(_event);
				if(!target)
					return;
				if(m_lcdWheelEncoder != target)
				{
					m_lcdWheelEncoder = target;
					m_lcdWheelAccumulator.reset();
				}
				const auto steps = m_lcdWheelAccumulator.add(
					juceRmlUi::ElemKnob::mouseWheelValueDelta(
						g_encoderRange, _event),
					g_encoderBurstCap);
				if(steps != 0)
					emitEncoderSteps(static_cast<md::PanelEncoder>(
						static_cast<unsigned>(md::PanelEncoder::DataEntryA) + *target), steps);
				_event.StopPropagation();
			});
		m_lcdCanvas->repaint();

		// LED/LCD presentation follows the renderer at roughly 60 Hz. Firmware-facing
		// panel edges retain their established 33 ms cadence on a separate timer.
		startTimer(g_presentationTimerId,
			g_presentationTimerIntervalMilliseconds);
		startTimer(g_panelTimerId, g_panelTimerIntervalMilliseconds);
	}

	void Editor::updateLcdInteractionState()
	{
		const auto enabled = getProcessor().getConfig().getBoolValue(
			lcdInteraction::configKey, lcdInteraction::defaultEnabled);
		const auto oldState = m_lcdInteractionState;
		m_lcdInteractionState = enabled && m_frontPanelSnapshotValid
			? lcdInteraction::classify(m_frontPanelSnapshot, getModel(), m_encoderPress.active() || m_midiEncoderPushMask != 0)
			: std::nullopt;
		m_lcdInteractionInputChanged = false;
		const auto identityChanged = oldState.has_value() != m_lcdInteractionState.has_value()
			|| (oldState && m_lcdInteractionState
				&& (oldState->identityToken != m_lcdInteractionState->identityToken
					|| oldState->layout != m_lcdInteractionState->layout
					|| oldState->activeEncoderMask != m_lcdInteractionState->activeEncoderMask));
		if(m_lcdDragGesture.active()
			&& (!m_lcdInteractionState || !m_lcdDragGesture.validFor(*m_lcdInteractionState)))
			cancelLcdGesture();
		if(identityChanged)
			clearLcdHover();
		else if(m_lcdHoverEncoder && (!m_lcdInteractionState
			|| (m_lcdInteractionState->activeEncoderMask & (1u << *m_lcdHoverEncoder)) == 0))
			clearLcdHover();
	}

	std::optional<unsigned> Editor::lcdTargetAt(const Rml::Event& _event) const
	{
		if(!m_lcdCanvas || !m_lcdInteractionState)
			return std::nullopt;
		const auto mouse = juceRmlUi::helper::getMousePos(_event);
		auto offset = m_lcdCanvas->GetAbsoluteOffset(Rml::BoxArea::Content);
		auto display = m_lcdCanvas->GetBox().GetSize(Rml::BoxArea::Content);
		const auto pixelAligned = m_pixelPerfectPanel && m_pixelPerfectPanel->isEnabled();
		// Pixel-aligned canvases draw a snapped quad, which need not coincide with
		// the unsnapped layout box. Use the quad actually rendered for input too.
		if(pixelAligned)
			if(const auto rendered = m_lcdCanvas->getRenderedRect())
			{
				offset = rendered->origin;
				display = rendered->size;
			}
		auto paint = m_lcdCanvas->getPaintSize();
		// A pointer can arrive before the canvas has completed its first Render and
		// allocated a texture. In that brief interval the box is already laid out,
		// so its content size is the correct unpadded fallback paint size.
		if(paint.x <= 0 || paint.y <= 0)
			paint = {static_cast<int>(display.x), static_cast<int>(display.y)};
		const auto viewport = lcdInteraction::Viewport::create(display.x, display.y,
			paint.x, paint.y, pixelAligned);
		const auto point = viewport.displayToNative(mouse.x - offset.x, mouse.y - offset.y);
		if(!point)
			return std::nullopt;
		return lcdInteraction::hitTest(*m_lcdInteractionState,
			static_cast<int>(std::floor(point->x)), static_cast<int>(std::floor(point->y)));
	}

	void Editor::updateLcdHover(const Rml::Event& _event)
	{
		const auto target = lcdTargetAt(_event);
		if(target == m_lcdHoverEncoder)
			return;
		m_lcdHoverEncoder = target;
		m_lcdWheelEncoder.reset();
		m_lcdWheelAccumulator.reset();
		if(m_lcdCanvas)
		{
			if(target)
				m_lcdCanvas->SetProperty("cursor", "ns-resize");
			else
				m_lcdCanvas->RemoveProperty(Rml::PropertyId::Cursor);
		}
	}

	void Editor::clearLcdHover()
	{
		if(!m_lcdHoverEncoder && !m_lcdWheelEncoder)
			return;
		m_lcdHoverEncoder.reset();
		m_lcdWheelEncoder.reset();
		m_lcdWheelAccumulator.reset();
		if(m_lcdCanvas)
			m_lcdCanvas->RemoveProperty(Rml::PropertyId::Cursor);
	}

	void Editor::cancelLcdGesture()
	{
		m_lcdDragGesture.cancel();
	}

	void Editor::applyPixelPerfectPanel()
	{
		if (auto* component = getRmlComponent())
		{
			if (!m_pixelPerfectPanel)
				m_pixelPerfectPanel = std::make_unique<PixelPerfectPanel>();
			m_pixelPerfectPanel->apply(*component, m_lcdCanvas,
				getProcessor().getConfig().getBoolValue(PixelPerfectPanel::configKey, PixelPerfectPanel::defaultEnabled));
		}
	}

	void Editor::applyLcdInteraction()
	{
		m_lcdInteractionInputChanged = true;
		updateLcdInteractionState();
	}

	bool Editor::isStandalone() const
	{
		return getProcessor().wrapperType == juce::AudioProcessor::wrapperType_Standalone;
	}

	void Editor::applyComputerKeyboard()
	{
		const auto standalone = isStandalone();
		m_computerKeyboardEnabled = getProcessor().getConfig().getBoolValue(
			computerKeyboard::configKey(standalone), computerKeyboard::defaultEnabled(standalone));
		// Switched off: the presentation timer's reconciliation lets go of held keys.
	}

	void Editor::createButtons()
	{
		cancelPanelInputGestures();
		m_panelButtonBindings.clear();
		const auto model = getModel();

		for (const auto& pb : g_panelButtons)
		{
			auto* b = findChild<juceRmlUi::ElemButton>(pb.id, false);
			if(!b)
				continue;

			const auto packet = md::panelPacket(model, pb.control);
			if(!packet)
			{
				b->SetProperty(Rml::PropertyId::PointerEvents, Rml::Style::PointerEvents::None);
				continue;
			}

			const PanelButtonBinding binding{ pb.control, b, *packet };
			m_panelButtonBindings.push_back(binding);

			// On the hardware, A/E through D/H are held while a trig key chooses the
			// pattern number. A normal MM bank click therefore keeps its existing latch.
			// When another Shift-held control is active, the bank acts as an ordinary
			// momentary target so chords such as FUNCTION + BANK remain exact.
			if(model == md::MachineModel::Monomachine
				&& panelAffordances::isPatternBank(pb.control))
				b->SetAttribute("title",
					"Click to hold this bank until a trig; Shift uses the same bank latch");
			else if(isTrigger(pb.control))
				b->SetAttribute("title",
					"Shift-click to hold this trig; release Shift to let go");
			else
				b->SetAttribute("title",
					"Shift-click to hold; use another control; release Shift to let go");

			juceRmlUi::EventListener::Add(b, Rml::EventId::Mousedown,
				[this, binding](Rml::Event& _event)
			{
				panelButtonDown(binding, _event.GetParameter<int>("shift_key", 0) != 0);
			});

			// Mouseout releases too, otherwise dragging off a button leaves it held.
			const auto release = [this, binding](Rml::Event&)
			{
				panelButtonUp(binding);
			};
			juceRmlUi::EventListener::Add(b, Rml::EventId::Mouseup, release);
			juceRmlUi::EventListener::Add(b, Rml::EventId::Mouseout, release);
		}

		if(auto* const document = getDocument())
		{
			juceRmlUi::EventListener::Add(document, Rml::EventId::Keyup,
				[this](const Rml::Event& _event)
				{
					if(!juceRmlUi::helper::getKeyModAlt(_event))
						releaseEncoderPress();
					if(_event.GetParameter<int>("shift_key", 0) == 0
						&& !m_shiftPanelLatch.empty())
						releasePanelButtonGestures();
				});
			juceRmlUi::EventListener::Add(document, Rml::EventId::Keydown,
				[this](Rml::Event& _event)
				{
					if(juceRmlUi::helper::getKeyIdentifier(_event) != Rml::Input::KI_ESCAPE
						|| (m_keyboardPanelKeys.empty()
							&& m_shiftPanelLatch.empty() && m_activePanelButtons.empty()
							&& m_panelGesturePackets.empty() && !m_patternBankPacket
							&& !m_encoderPress.active() && !m_lcdDragGesture.active() && m_panelSteps.empty()))
						return;
					_event.StopPropagation();
					cancelPanelInputGestures();
				});
			juceRmlUi::EventListener::Add(document, Rml::EventId::Mouseup,
				[this](Rml::Event& _event)
				{
					if(juceRmlUi::helper::getMouseButton(_event) == juceRmlUi::MouseButton::Left)
					{
						releaseEncoderPress();
						cancelLcdGesture();
					}
				});
			juceRmlUi::EventListener::Add(document, Rml::EventId::Dragend,
				[this](Rml::Event&)
				{
					releaseEncoderPress();
					cancelLcdGesture();
				});
		}
	}

	void Editor::panelButtonDown(const PanelButtonBinding& _binding, const bool _shiftDown)
	{
		if(getModel() == md::MachineModel::Monomachine
			&& panelAffordances::isPatternBank(_binding.control))
		{
			if(!_shiftDown && !m_shiftPanelLatch.empty())
				releasePanelButtonGestures();
			if(panelAffordances::usesPersistentPatternBankLatch(getModel(),
				_binding.control, !m_shiftPanelLatch.empty()))
			{
				togglePatternBankLatch(_binding.button, _binding.packet);
				return;
			}
		}
		pressPanelButton(_binding.button, _binding.control, _binding.packet, _shiftDown);
	}

	void Editor::panelButtonUp(const PanelButtonBinding& _binding)
	{
		releasePanelButton(_binding.button, _binding.control, _binding.packet);
	}

	void Editor::pressPanelButton(juceRmlUi::ElemButton* const _button,
		const md::PanelControl _control, const md::PanelPacket& _packet,
		const bool _shiftDown)
	{
		if(!_button || _button->isChecked())
			return;

		// A missing native key-up must never let an earlier hold leak into a new,
		// unmodified click before the timer fail-safe gets its next turn.
		if(!_shiftDown && !m_shiftPanelLatch.empty())
			releasePanelButtonGestures();

		const auto action = m_shiftPanelLatch.press(_control, _shiftDown);
		if(action == panelAffordances::ShiftPanelLatch::PressAction::Ignored)
			return;

		if(getModel() == md::MachineModel::Monomachine && !isTrigger(_control))
			releasePatternBankLatch();

		juceRmlUi::ElemButton::setChecked(_button, true);
		if(action == panelAffordances::ShiftPanelLatch::PressAction::Momentary)
			m_activePanelButtons.push_back({ _button, _packet });

		const auto combined = m_panelRows.press(_packet);
		(void)sendPanelEvent(combined.row, combined.mask);
	}

	void Editor::releasePanelButton(juceRmlUi::ElemButton* const _button,
		const md::PanelControl _control, const md::PanelPacket& _packet)
	{
		if(m_shiftPanelLatch.contains(_control))
			return;

		const auto it = std::find_if(m_activePanelButtons.begin(), m_activePanelButtons.end(),
			[_button](const ActivePanelButton& _active) { return _active.button == _button; });
		if(it == m_activePanelButtons.end())
			return;

		m_activePanelButtons.erase(it);
		juceRmlUi::ElemButton::setChecked(_button, false);
		const auto combined = m_panelRows.release(_packet);
		(void)sendPanelEvent(combined.row, combined.mask);
		if(getModel() == md::MachineModel::Monomachine && isTrigger(_control))
			releasePatternBankLatch();
	}

	void Editor::releaseActivePanelButtons()
	{
		while(!m_activePanelButtons.empty())
		{
			const auto active = m_activePanelButtons.back();
			m_activePanelButtons.pop_back();
			if(active.button)
				juceRmlUi::ElemButton::setChecked(active.button, false);
			const auto combined = m_panelRows.release(active.packet);
			(void)sendPanelEvent(combined.row, combined.mask);
		}
	}

	void Editor::createPanelAffordances()
	{
		const auto bindChordList = [this](const auto& _shortcuts)
		{
			for(const auto& shortcut : _shortcuts)
				bindPanelChord(shortcut.id, shortcut.control);
		};

		const auto bindPage = [this](const char* const _id, const auto _select)
		{
			auto* element = findChild(_id, false);
			if(!element)
				return;
			element->SetClass(panelAffordances::g_affordanceClass, true);
			juceRmlUi::EventListener::Add(element, Rml::EventId::Click, [this, _select](Rml::Event&)
			{
				releasePanelButtonGestures();
				_select();
			});
		};

		if(getModel() == md::MachineModel::Machinedrum)
		{
			for(int track = 0; track < 16; ++track)
			{
				const auto id = std::to_string(track);
				bindPage((panelAffordances::g_drumLedPrefix + id).c_str(),
					[this, track] { selectMachinedrumTrack(track); });
				bindPage((panelAffordances::g_trackLabelPrefix + id).c_str(),
					[this, track] { selectMachinedrumTrack(track); });
				bindPage((panelAffordances::g_trigLabelPrefix + id).c_str(),
					[this, track] { selectMachinedrumTrack(track); });
			}

			bindChordList(panelAffordances::g_machinedrumShortcuts);

			for(size_t page = 0; page < panelAffordances::g_machinedrumDataPages.size(); ++page)
				bindPage(panelAffordances::g_machinedrumDataPages[page],
					[this, page] { selectMachinedrumDataPage(static_cast<int>(page)); });
			return;
		}

		for(int track = 0; track < 6; ++track)
		{
			const auto control = static_cast<md::PanelControl>(
				static_cast<int>(md::PanelControl::Track1) + track);
			const auto id = std::to_string(track);
			bindPanelTarget((panelAffordances::g_drumLedPrefix + id).c_str(), control);
			bindPanelTarget((panelAffordances::g_trackLabelPrefix + id).c_str(), control);
			bindPanelChord((panelAffordances::g_trackMutePrefix + id).c_str(), control);
		}

		bindChordList(panelAffordances::g_monomachineShortcuts);

		for(size_t page = 0; page < panelAffordances::g_monomachineDataPages.size(); ++page)
			bindPage(panelAffordances::g_monomachineDataPages[page],
				[this, page] { selectMonomachineDataPage(static_cast<int>(page)); });

		for(size_t mode = 0; mode < panelAffordances::g_monomachineTrigModes.size(); ++mode)
			bindPage(panelAffordances::g_monomachineTrigModes[mode],
				[this, mode] { selectMonomachineTrigMode(static_cast<int>(mode)); });
	}

	void Editor::bindPanelTarget(const char* const _id, const md::PanelControl _control)
	{
		auto* element = findChild(_id, false);
		if(!element)
			return;

		element->SetClass(panelAffordances::g_affordanceClass, true);
		juceRmlUi::EventListener::Add(element, Rml::EventId::Mousedown,
			[this, element, _control](Rml::Event&)
		{
			beginPanelGesture(element, { _control });
		});

		const auto release = [this](Rml::Event&) { endPanelGesture(); };
		juceRmlUi::EventListener::Add(element, Rml::EventId::Mouseup, release);
		juceRmlUi::EventListener::Add(element, Rml::EventId::Mouseout, release);
	}

	void Editor::bindPanelChord(const char* const _id, const md::PanelControl _control)
	{
		auto* element = findChild(_id, false);
		if(!element)
			return;

		element->SetClass(panelAffordances::g_affordanceClass, true);
		juceRmlUi::EventListener::Add(element, Rml::EventId::Mousedown,
			[this, element, _control](Rml::Event&)
		{
			beginPanelGesture(element, { md::PanelControl::Function, _control });
		});

		const auto release = [this](Rml::Event&) { endPanelGesture(); };
		juceRmlUi::EventListener::Add(element, Rml::EventId::Mouseup, release);
		juceRmlUi::EventListener::Add(element, Rml::EventId::Mouseout, release);
	}

	void Editor::beginPanelGesture(Rml::Element* const _element,
		const std::initializer_list<md::PanelControl> _controls)
	{
		// Direct labels own their complete gesture. Ending an existing Shift hold
		// avoids duplicate row bits and accidental three-control chords.
		releasePanelButtonGestures();
		endPanelGesture();

		m_panelGestureElement = _element;
		m_panelGestureElement->SetClass("active", true);

		for(const auto control : _controls)
		{
			const auto packet = md::panelPacket(getModel(), control);
			if(!packet)
				continue;

			m_panelGesturePackets.push_back(*packet);
			const auto combined = m_panelRows.press(*packet);
			(void)sendPanelEvent(combined.row, combined.mask);
		}
	}

	void Editor::endPanelGesture()
	{
		if(m_panelGestureElement)
			m_panelGestureElement->SetClass("active", false);

		// Release in reverse order so a chord lets go of the target before FUNCTION.
		for(auto it = m_panelGesturePackets.rbegin(); it != m_panelGesturePackets.rend(); ++it)
		{
			const auto combined = m_panelRows.release(*it);
			(void)sendPanelEvent(combined.row, combined.mask);
		}

		m_panelGesturePackets.clear();
		m_panelGestureElement = nullptr;
	}

	void Editor::releasePanelButtonGestures()
	{
		releaseEncoderPress();
		// Finish every momentary target before its Shift-held modifier. This also
		// makes a later mouse-up harmless when key-up or focus loss ends the gesture.
		releaseActivePanelButtons();

		m_shiftPanelLatch.releaseAll([this](const md::PanelControl _control)
		{
			for(const auto& panelButton : g_panelButtons)
			{
				if(panelButton.control != _control)
					continue;
				if(auto* const button = findChild<juceRmlUi::ElemButton>(panelButton.id, false))
					juceRmlUi::ElemButton::setChecked(button, false);
				break;
			}

			if(const auto packet = md::panelPacket(getModel(), _control))
			{
				const auto combined = m_panelRows.release(*packet);
				(void)sendPanelEvent(combined.row, combined.mask);
			}
		});

		// A pattern bank acts as the modifier in the MM bank + trig chord. Let go
		// of every target trig before releasing that modifier.
		releasePatternBankLatch();
	}

	void Editor::cancelPanelInputGestures()
	{
		// Do not resume a deferred page request after Escape or focus loss.
		m_panelSteps.clear();
		m_panelSettleTicks = 0;
		m_machinedrumDataPageTarget = {};
		m_monomachineDataPageTarget = {};
		m_monomachineTrigModeTarget = {};
		cancelLcdGesture();
		endPanelGesture();
		releasePanelButtonGestures();
		releaseAllPanelInputs();
	}

	void Editor::releaseEncoderPress()
	{
		const auto wasActive = m_encoderPress.active();
		if(const auto packet = m_encoderPress.release())
		{
			const auto combined = m_panelRows.release(*packet);
			(void)sendPanelEvent(combined.row, combined.mask);
		}
		if(m_pressedEncoder)
			m_pressedEncoder->SetClass("encoderPressed", false);
		m_pressedEncoder = nullptr;
		if(wasActive)
		{
			// The held-switch state is a classifier input. Restore hit targets
			// immediately even if a short press never produced an LCD redraw.
			m_lcdInteractionInputChanged = true;
			updateLcdInteractionState();
		}
	}

	void Editor::globalFocusChanged(juce::Component* const _focusedComponent)
	{
		auto* const panel = getRmlComponent();
		if(panel && _focusedComponent
			&& (_focusedComponent == panel || panel->isParentOf(_focusedComponent)))
			return;

		cancelPanelInputGestures();
	}

	// Lets go of what the mouse holds. Keys held from panel MIDI stay down.
	void Editor::releaseAllPanelInputs()
	{
		while(!m_keyboardPanelKeys.empty())
			setPanelKey(m_keyboardPanelKeys.back().keyCode, false);
		m_navigationPress.reset();
		for(uint8_t row = 0x20; row <= 0x26; ++row)
		{
			if(m_panelRows.mask(row) == 0 && m_navigationRows.mask(row) == 0)
				continue;
			(void)m_navigationRows.releaseRow(row);
			const auto combined = m_panelRows.releaseRow(row);
			(void)sendPanelEvent(combined.row, combined.mask);
		}
	}

	bool Editor::panelKeyboardAllowed()
	{
		auto* const panel = getRmlComponent();
		if(!m_computerKeyboardEnabled || !panel || settingsOpened()
			|| panel->isCurrentlyBlockedByAnotherModalComponent())
			return false;
		// A value typed into one of the board's fields takes the keys.
		if(m_sequencerView && m_sequencerView->isTyping())
			return false;

		juceRmlUi::RmlInterfaces::ScopedAccess access(*panel);
		// Native dialogs and Rml popup menus retain their normal keyboard handling.
		if(auto* const focused = panel->getContext()->GetFocusElement())
			if(focused->GetOwnerDocument() != getDocument())
				return false;

		return true;
	}

	computerKeyboard::Map& Editor::getComputerKeyboard() const
	{
		return dynamic_cast<AudioPluginAudioProcessor&>(getProcessor()).getComputerKeyboard();
	}

	bool Editor::keyPressed(const juce::KeyPress& _key, juce::Component*)
	{
		// Record the native key so key-up releases the right hold even after a modifier changed the
		// reported character, and so a Mac key matches its binding with Shift or Option held.
		int nativeKeyCode = -1;
		bool repeat = false;
#if JUCE_MAC
		nativeKeyCode = currentPanelNativeKeyCode(true, &repeat);
#endif
		// Command and Control shortcuts belong to the system and the host, also while learning.
		const auto modifiers = _key.getModifiers();
		const bool reserved = modifiers.isCtrlDown() || modifiers.isCommandDown();
		const bool escape = _key.getKeyCode() == juce::KeyPress::escapeKey;
		auto& keys = getComputerKeyboard();

		if(keys.isLearning())
		{
			// Ahead of RmlUi, so the key neither types into the page nor closes it.
			if(escape)
			{
				keys.cancelLearn();
				return true;
			}
			if(reserved)
				return false;
			if(!repeat)
			{
				const computerKeyboard::Key key{computerKeyboard::normaliseKeyCode(_key.getKeyCode()),
					nativeKeyCode, computerKeyLabel(_key.getKeyCode())};
				keys.learn(key);
			}
			return true;
		}

		const auto describe = [&](const std::string& _outcome)
		{
			if(!repeat)
				keys.setLastKey(_key.getTextDescription().toStdString() + ": " + _outcome);
		};
		const auto binding = [&]() -> std::string
		{
			const auto target = keys.find(_key.getKeyCode(), nativeKeyCode);
			return target ? computerKeyTargetLabel(*target) : std::string("not bound");
		};

		if(!panelKeyboardAllowed())
		{
			// The settings page shows what the key would do, so it doubles as a key tester.
			if(settingsOpened() && !reserved && !escape)
				describe(binding() + (m_computerKeyboardEnabled ? "" : " (the computer keyboard is switched off here)"));
			return false;
		}
		// Cancel before the base editor's Rml listener sees Escape. With no hold, Escape goes on as usual.
		if(escape)
		{
			if(m_keyboardPanelKeys.empty() && m_shiftPanelLatch.empty()
				&& m_activePanelButtons.empty() && m_panelGesturePackets.empty()
				&& !m_patternBankPacket && !m_encoderPress.active() && !m_lcdDragGesture.active() && m_panelSteps.empty())
				return false;
			cancelPanelInputGestures();
			return true;
		}
		if(reserved)
		{
			describe("left to the system");
			return false;
		}
		// Intercept before RmlUi uses arrows on a focused knob or Enter on the last mouse target.
		const bool used = setPanelKey(_key.getKeyCode(), true, nativeKeyCode, repeat);
		describe(binding());
		return used;
	}

	bool Editor::keyStateChanged(const bool _isKeyDown, juce::Component*)
	{
		if(_isKeyDown) return false;
		int releasedNativeKeyCode = -1;
#if JUCE_MAC
		releasedNativeKeyCode = currentPanelNativeKeyCode(false);
#endif
		return releaseInactivePanelKeys(juce::ModifierKeys::getCurrentModifiersRealtime(), releasedNativeKeyCode);
	}

	void Editor::refreshKeyboardFeedback(const std::string& id)
	{
		auto* panel = getRmlComponent();
		if(!panel || id.empty()) return;
		juceRmlUi::RmlInterfaces::ScopedAccess access(*panel);
		auto* element = findChild(id, false);
		if(!element) return;

		const bool down = std::any_of(m_keyboardPanelKeys.begin(), m_keyboardPanelKeys.end(),
			[&id](const KeyboardPanelKey& key) { return key.feedbackId == id; });
		if(element->IsClassSet("keyboardHeld") == down) return;
		// :checked belongs to the mouse latch; changing it here would block a
		// real mouse-down on the same button. Share only the skin's press style.
		element->SetClass("keyboardHeld", down);
		panel->enqueueUpdateOnce();
	}

	bool Editor::setPanelKey(const int _rawKeyCode, const bool _pressed, const int _nativeKeyCode, const bool _repeat)
	{
		const auto keyCode = computerKeyboard::normaliseKeyCode(_rawKeyCode);
		const auto held = std::find_if(m_keyboardPanelKeys.begin(), m_keyboardPanelKeys.end(),
			[keyCode, _nativeKeyCode](const KeyboardPanelKey& _key)
			{
				return _key.keyCode == keyCode || (_nativeKeyCode >= 0 && _key.nativeKeyCode == _nativeKeyCode);
			});
		if(!_pressed)
		{
			if(held == m_keyboardPanelKeys.end()) return false;
			const auto packet = held->packet;
			const auto feedbackId = std::move(held->feedbackId);
			m_keyboardPanelKeys.erase(held);
			refreshKeyboardFeedback(feedbackId);
			// Rebuild the keyboard's share from the keys still held: each keeps the packet it pressed.
			m_keyboardPanelRows.reset();
			for(const auto& key : m_keyboardPanelKeys)
				(void)m_keyboardPanelRows.press(key.packet);
			const auto combined = m_keyboardPanelRows.combined(packet.row);
			(void)sendPanelEvent(combined.row, combined.mask);
			if(getModel() == md::MachineModel::Monomachine && packet.row <= 0x21)
				releasePatternBankLatch();
			return true;
		}
		// Firmware handles held buttons; OS repeat must not repeat actions.
		if(held != m_keyboardPanelKeys.end()) return true;

		const auto model = getModel();
		const auto target = getComputerKeyboard().find(keyCode, _nativeKeyCode);
		if(!target) return false;
		const auto packet = computerKeyboard::packetOf(model, *target);
		if(!packet) return false;
		// Consume repeats of a bound key even after Escape or focus loss cleared
		// its hold. An autorepeat is never the start of a new panel press.
		if(_repeat) return true;
		m_keyboardPanelKeys.push_back({keyCode, _nativeKeyCode, *packet, keyboardFeedbackId(model, *packet)});
		refreshKeyboardFeedback(m_keyboardPanelKeys.back().feedbackId);
		const auto combined = m_keyboardPanelRows.press(*packet);
		(void)sendPanelEvent(combined.row, combined.mask);
		return true;
	}

	bool Editor::releaseInactivePanelKeys(const juce::ModifierKeys, const int _releasedNativeKeyCode)
	{
		if(m_keyboardPanelKeys.empty()) return false;
		if(!panelKeyboardAllowed() || !getRmlComponent()->hasKeyboardFocus(true))
		{
			cancelPanelInputGestures();
			return true;
		}
		bool released = false;
		for(auto i = m_keyboardPanelKeys.size(); i-- > 0;)
		{
			const auto& key = m_keyboardPanelKeys[i];
			// AppKit can deliver a key that is absent from Quartz's session state,
			// and JUCE clears its Mac key cache on modifier changes. Only the
			// matching native key-up or cancellation may end a native hold.
			const bool down = key.nativeKeyCode >= 0 ? key.nativeKeyCode != _releasedNativeKeyCode
				: juce::KeyPress::isKeyCurrentlyDown(key.keyCode);
			if(!down)
			{
				setPanelKey(key.keyCode, false);
				released = true;
			}
		}
		return released;
	}

	void Editor::queuePanelPulse(const md::PanelControl _control, const int _count)
	{
		if(_count <= 0)
			return;

		const auto packet = md::panelPacket(getModel(), _control);
		if(!packet)
			return;

		releasePatternBankLatch();

		for(int i = 0; i < _count; ++i)
		{
			m_panelSteps.push_back({ *packet, true });
			m_panelSteps.push_back({ *packet, false });
		}
	}

	// One step per timer tick, so the firmware sees distinct press and release edges.
	void Editor::servicePanelQueue()
	{
		if(m_panelSteps.empty())
		{
			servicePanelNavigation();
			return;
		}

		const auto step = m_panelSteps.front();

		if(step.press && !m_navigationPress)
		{
			// Direct page/mode selection uses unmodified panel presses. A queued
			// SYNTHESIS press under FUNCTION, for example, would open the MD LFO.
			// Any source counts, panel MIDI included.
			const auto held = [this](const md::PanelPacket& p)
			{
				return (m_panelRows.combined(p.row).mask & p.mask) != 0;
			};
			const auto function = md::panelPacket(getModel(), md::PanelControl::Function);
			if((function && held(*function)) || held(step.packet)) return;
		}
		// The queued pulse owns its bit independently: its release must preserve
		// a mouse or keyboard press on the same button received in the meantime.
		// The FIFO retains rejected row states for recovery. Keep that requested
		// state authoritative during retries and clear it explicitly on cancellation.
		m_navigationPress = step.press ? std::optional{step.packet} : std::nullopt;
		const auto combined = step.press ? m_navigationRows.press(step.packet) : m_navigationRows.release(step.packet);
		if(!sendPanelEvent(combined.row, combined.mask))
			return;
		m_panelSteps.pop_front();

		// Give the firmware a complete timer interval to update its LED readback
		// before deciding whether the pending direct-selection target needs another
		// pulse. This also makes a rapid replacement request use observed state.
		if(m_panelSteps.empty() && !step.press)
			m_panelSettleTicks = 1;
	}

	void Editor::servicePanelNavigation()
	{
		if(!m_panelSteps.empty())
			return;

		if(m_panelSettleTicks > 0)
		{
			--m_panelSettleTicks;
			return;
		}

		if(!m_frontPanelSnapshotValid)
			return;
		const auto& frontPanel = m_frontPanelSnapshot;

		if(getModel() == md::MachineModel::Machinedrum)
		{
			const auto target = m_machinedrumDataPageTarget.target();
			if(!target)
				return;

			constexpr md::FrontPanel::StatusLed pages[] =
			{
				md::FrontPanel::StatusLed::Synthesis,
				md::FrontPanel::StatusLed::Effects,
				md::FrontPanel::StatusLed::Routing,
			};
			std::array<bool, panelAffordances::g_machinedrumDataPages.size()> active{};
			for(size_t page = 0; page < active.size(); ++page)
				active[page] = frontPanel.getStatusLed(pages[page]);

			const auto current = panelAffordances::singleActiveIndex(active);
			if(!current || m_machinedrumDataPageTarget.completeIfAt(*current))
				return;

			const auto plan = panelAffordances::machinedrumDataPagePlan(*current, *target);
			if(plan && m_machinedrumDataPageTarget.beginAttempt())
				queuePanelPulse(plan->control);
			return;
		}

		const auto dataTarget = m_monomachineDataPageTarget.target();
		if(dataTarget)
		{
			constexpr uint8_t banks[] = { 0x25, 0x25, 0x25, 0x25, 0x26, 0x26, 0x26 };
			constexpr uint8_t bits[] = { 4, 5, 6, 7, 0, 1, 2 };
			std::array<bool, panelAffordances::g_monomachineDataPages.size()> active{};
			for(size_t page = 0; page < active.size(); ++page)
			{
				const auto raw = frontPanel.getLedBankRaw(banks[page]);
				active[page] = (raw & static_cast<uint8_t>(1u << bits[page])) == 0;
			}

			const auto current = panelAffordances::singleActiveIndex(active);
			if(current && !m_monomachineDataPageTarget.completeIfAt(*current))
			{
				const auto plan = panelAffordances::monomachineDataPagePlan(*current, *dataTarget);
				if(plan && m_monomachineDataPageTarget.beginAttempt())
				{
					queuePanelPulse(plan->control);
					return;
				}
			}
		}

		const auto modeTarget = m_monomachineTrigModeTarget.target();
		if(!modeTarget)
			return;

		const auto raw = frontPanel.getLedBankRaw(0x27);
		const bool amp = (raw & (1u << 1)) == 0;
		const bool filter = (raw & (1u << 2)) == 0;
		const bool lfo = (raw & (1u << 3)) == 0;
		const std::array<bool, panelAffordances::g_monomachineTrigModes.size()> active
		{{
			amp && !filter && !lfo,
			!amp && filter && !lfo,
			!amp && !filter && lfo,
			amp && filter && lfo,
		}};

		const auto current = panelAffordances::singleActiveIndex(active);
		if(!current || m_monomachineTrigModeTarget.completeIfAt(*current))
			return;

		const auto plan = panelAffordances::monomachineTrigModePlan(*current, *modeTarget);
		if(plan && m_monomachineTrigModeTarget.beginAttempt())
			queuePanelPulse(plan->control);
	}

	void Editor::selectMachinedrumTrack(const int _track)
	{
		const auto body = md::midiProtocol::selectTrack(_track);
		synthLib::SMidiEvent event(synthLib::MidiEventSource::Editor);
		event.sysex.reserve(body.size() + 2);
		event.sysex.push_back(0xf0);
		event.sysex.insert(event.sysex.end(), body.begin(), body.end());
		event.sysex.push_back(0xf7);
		getProcessor().addMidiEvent(event);
	}

	void Editor::selectMachinedrumDataPage(const int _page)
	{
		if(m_machinedrumDataPageTarget.request(_page))
			servicePanelNavigation();
	}

	void Editor::selectMonomachineDataPage(const int _page)
	{
		if(m_monomachineDataPageTarget.request(_page))
			servicePanelNavigation();
	}

	void Editor::selectMonomachineTrigMode(const int _mode)
	{
		if(m_monomachineTrigModeTarget.request(_mode))
			servicePanelNavigation();
	}

	void Editor::togglePatternBankLatch(juceRmlUi::ElemButton* const _button, const md::PanelPacket& _packet)
	{
		const auto wasLatched = m_patternBankButton == _button;
		releasePatternBankLatch();
		if(wasLatched)
			return;

		m_patternBankButton = _button;
		m_patternBankPacket = _packet;
		juceRmlUi::ElemButton::setChecked(_button, true);

		const auto combined = m_panelRows.press(_packet);
		(void)sendPanelEvent(combined.row, combined.mask);
	}

	void Editor::releasePatternBankLatch()
	{
		if(!m_patternBankPacket)
			return;

		if(m_patternBankButton)
			juceRmlUi::ElemButton::setChecked(m_patternBankButton, false);

		const auto combined = m_panelRows.release(*m_patternBankPacket);
		(void)sendPanelEvent(combined.row, combined.mask);

		m_patternBankButton = nullptr;
		m_patternBankPacket.reset();
	}

	void Editor::createEncoders()
	{
		for(uint32_t i=0; i<8; ++i)
		{
			auto* k = findChild<juceRmlUi::ElemKnob>(g_encoderIds[i], false);
			m_encoders[i] = k;
			configureEncoder(k, static_cast<md::PanelEncoder>(i), m_encLast[i], m_encAccum[i]);
		}

		m_levelEncoder = findChild<juceRmlUi::ElemKnob>("encLevel", false);
		configureEncoder(m_levelEncoder, md::PanelEncoder::Level, m_levelLast, m_levelAccum);

		m_soundEncoder = findChild<juceRmlUi::ElemKnob>("encSound", false);
		configureEncoder(m_soundEncoder, md::PanelEncoder::SoundSelection,
			m_soundLast, m_soundAccum);
	}

	void Editor::registerSettings(std::vector<std::unique_ptr<jucePluginEditorLib::SettingsPlugin>>& _plugins)
	{
		jucePluginEditorLib::Editor::registerSettings(_plugins);

		// Right after MIDI Learn, the page it is closest to.
		auto position = _plugins.end();
		for(auto it = _plugins.begin(); it != _plugins.end(); ++it)
		{
			if((*it)->getCategoryName() == "MIDI Learn")
			{
				position = it + 1;
				break;
			}
		}
		position = _plugins.insert(position, std::make_unique<SettingsPanelMidi>(*this));
		_plugins.insert(position + 1, std::make_unique<SettingsKeyboard>(*this));
	}

	std::string Editor::getSettingsTemplateSuffix() const
	{
		return getModel() == md::MachineModel::Monomachine ? "Monomachine" : "Machinedrum";
	}

	std::unique_ptr<jucePluginEditorLib::SettingsDeviceSpecific> Editor::createDeviceSpecificSettings(
		const std::string& _templateName, Rml::Element* _root)
	{
		if (_templateName == "tus_settings_gui_Machinedrum" || _templateName == "tus_settings_gui_Monomachine")
			return std::make_unique<SettingsPanelFeel>(*this, _root);
		if (_templateName == "tus_settings_dspaudio_Machinedrum" || _templateName == "tus_settings_dspaudio_Monomachine")
			return std::make_unique<SettingsAudioInput>(getProcessor(), _root);
		return jucePluginEditorLib::Editor::createDeviceSpecificSettings(_templateName, _root);
	}

	void Editor::applyPanelSpeeds()
	{
		auto& config = getProcessor().getConfig();
		const auto wheelPercent = config.getIntValue("panelWheelSpeedPercent", 100);
		const auto encoderPercent = config.getIntValue("panelEncoderSpeedPercent", 100);

		// The knob "speed" property is the mouse distance for a full sweep, so a
		// higher user-facing percentage means a smaller property value. Base values
		// mirror the skins' RCSS defaults.
		const auto isMonomachine = getModel() == md::MachineModel::Monomachine;

		// juceRmlUi::Element::getProperty() reads the attribute before the RCSS
		// property, so setting the attribute both overrides the skin default and
		// raises the change notification that refreshes the knob's cached speed.
		const auto apply = [](juceRmlUi::ElemKnob* const _knob, const float _baseSpeed, const int _percent)
		{
			if (!_knob || _percent <= 0)
				return;
			_knob->SetAttribute("speed", _baseSpeed * 100.0f / static_cast<float>(_percent));
		};

		const float encoderBase = isMonomachine ? 150.0f : 120.0f;
		for (auto* knob : m_encoders)
			apply(knob, encoderBase, encoderPercent);
		apply(m_levelEncoder, isMonomachine ? 150.0f : 100.0f, encoderPercent);
		apply(m_soundEncoder, 1360.0f, wheelPercent);
	}

	void Editor::loadInstalledFactoryStorage()
	{
		if(m_model != md::MachineModel::Monomachine)
			return;

		auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(&getProcessor());
		if(!processor)
			return;

		const auto isExactStorage = [](const juce::File& _file)
		{
			return _file.existsAsFile()
				&& _file.getSize() == static_cast<juce::int64>(md::g_patchRamStateSize);
		};

		const auto configuredPath = getProcessor().getConfig().getValue(
			"mmFactoryStoragePath");
		const auto configured = configuredPath.isNotEmpty()
			? juce::File(configuredPath) : juce::File{};
		if(isExactStorage(configured))
		{
			confirmStorageImage(configured, StorageImageBookmark::Factory);
			return;
		}

		const auto conventional = processor->getInstalledFactoryStorageImage();
		if(isExactStorage(conventional))
		{
			confirmStorageImage(conventional, StorageImageBookmark::Factory);
			return;
		}

		// Factory content is user-supplied and is never embedded in the product.
		// The first successful selection becomes a convenient remembered slot.
		chooseStorageImage(StorageImageBookmark::Factory);
	}

	void Editor::chooseStorageImage()
	{
		chooseStorageImage(StorageImageBookmark::Other);
	}

	void Editor::chooseStorageImage(const StorageImageBookmark _bookmark)
	{
		if(m_model != md::MachineModel::Monomachine)
			return;
		if(!jucePluginEditorLib::fileChooserFlow::tryBegin(m_storageImageFlow,
			StorageImageFlow::None, StorageImageFlow::Choosing))
		{
			showStorageOperationResult(false,
				"Finish the open storage image dialog first.");
			return;
		}

		auto& config = getProcessor().getConfig();
		const auto factorySelection = _bookmark == StorageImageBookmark::Factory;
		const auto lastPath = config.getValue(factorySelection
			? "mmFactoryStoragePath" : "mmStorageImageLastPath");
		const auto lastDirectory = factorySelection ? juce::String{}
			: config.getValue("mmStorageImageLastDirectory");
		juce::File initial;
		if(lastPath.isNotEmpty())
		{
			const juce::File remembered(lastPath);
			initial = remembered.existsAsFile()
				? remembered : remembered.getParentDirectory();
		}
		if(!initial.existsAsFile() && lastDirectory.isNotEmpty())
			initial = juce::File(lastDirectory);
		if(initial == juce::File())
		{
			if(auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(&getProcessor()))
				initial = processor->getInstalledFactoryStorageImage().getParentDirectory();
		}
		if(!initial.exists())
			initial = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);

		m_storageFileChooser = std::make_unique<juce::FileChooser>(
			factorySelection
				? "Choose an exact 1 MiB factory storage image"
				: "Choose an exact 1 MiB storage image",
			initial, "*.bin", true);
		const auto safeRoot =
			juce::Component::SafePointer<juceRmlUi::RmlComponent>(getRmlComponent());
		const std::function<void(const juce::FileChooser&)> completion =
			jucePluginEditorLib::fileChooserFlow::makeGuardedCompletion(
				safeRoot, &m_storageImageFlow, StorageImageFlow::Choosing,
				StorageImageFlow::None,
				[this, _bookmark](const juce::FileChooser& _chooser)
				{
					const auto file = _chooser.getResult();
					if(!file.existsAsFile())
						return;
					confirmStorageImage(file, _bookmark);
				});
		m_storageFileChooser->launchAsync(
			juce::FileBrowserComponent::openMode
				| juce::FileBrowserComponent::canSelectFiles,
			completion);
	}

	void Editor::restorePreviousStorage()
	{
		if(m_model != md::MachineModel::Monomachine)
			return;
		auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(&getProcessor());
		if(!processor)
			return;
		const auto recovery = processor->getStorageRecoveryImage();
		if(!recovery.existsAsFile()
			|| recovery.getSize() != static_cast<juce::int64>(md::g_patchRamStateSize))
		{
			showStorageOperationResult(false,
				"No complete 1 MiB recovery image is available yet.\n\nExpected at:\n"
				+ recovery.getFullPathName());
			return;
		}
		confirmStorageImage(recovery, StorageImageBookmark::None);
	}

	bool Editor::hasStorageRecoveryImage() const
	{
		auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(&getProcessor());
		if(!processor || m_model != md::MachineModel::Monomachine)
			return false;
		const auto recovery = processor->getStorageRecoveryImage();
		return recovery.existsAsFile()
			&& recovery.getSize() == static_cast<juce::int64>(md::g_patchRamStateSize);
	}

	void Editor::confirmStorageImage(const juce::File& _file,
		const StorageImageBookmark _bookmark)
	{
		if(!jucePluginEditorLib::fileChooserFlow::tryBegin(m_storageImageFlow,
			StorageImageFlow::None, StorageImageFlow::AwaitingConfirmation))
		{
			showStorageOperationResult(false,
				"Finish the open storage image dialog first.");
			return;
		}

		if(!_file.existsAsFile()
			|| _file.getSize() != static_cast<juce::int64>(md::g_patchRamStateSize))
		{
			m_storageImageFlow = StorageImageFlow::None;
			showStorageOperationResult(false,
				"Storage was not changed. The selected image must be exactly 1 MiB.");
			return;
		}
		auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(&getProcessor());
		if(!processor)
		{
			m_storageImageFlow = StorageImageFlow::None;
			return;
		}
		const auto recoveryPath = processor->getStorageRecoveryImage().getFullPathName();

		const auto safeRoot =
			juce::Component::SafePointer<juceRmlUi::RmlComponent>(getRmlComponent());
		const genericUI::MessageBox::Callback completion =
			jucePluginEditorLib::fileChooserFlow::makeGuardedCompletion(
				safeRoot, &m_storageImageFlow,
				StorageImageFlow::AwaitingConfirmation, StorageImageFlow::None,
				[this, file = _file, _bookmark](
					const genericUI::MessageBox::Result _answer)
				{
					if(_answer != genericUI::MessageBox::Result::Yes)
						return;

					auto* const processor =
						dynamic_cast<AudioPluginAudioProcessor*>(&getProcessor());
					if(!processor)
						return;
					juce::String result;
					const bool loaded = processor->loadStorageImage(file, result);
					if(loaded && _bookmark != StorageImageBookmark::None)
					{
						auto& config = getProcessor().getConfig();
						if(_bookmark == StorageImageBookmark::Factory)
							config.setValue("mmFactoryStoragePath",
								file.getFullPathName());
						else
						{
							config.setValue("mmStorageImageLastPath",
								file.getFullPathName());
							config.setValue("mmStorageImageLastDirectory",
								file.getParentDirectory().getFullPathName());
						}
						config.saveIfNeeded();
					}
					showStorageOperationResult(loaded, result);
				});

		const auto message = "Load '" + _file.getFileName()
			+ "'?\n\nThis replaces every kit, pattern, song, and global in "
				"machine storage, then reboots the machine.\n\n"
				"A recovery copy of the current 1 MiB storage will be written first. "
				"If that backup cannot be saved, nothing will be changed.\n\nRecovery file:\n"
			+ recoveryPath;
		genericUI::MessageBox::showYesNo(genericUI::MessageBox::Icon::Warning,
			"Replace machine storage?", message.toStdString(), completion);
	}

	void Editor::showStorageOperationResult(const bool _success,
		const juce::String& _message)
	{
		genericUI::MessageBox::showOk(_success
				? genericUI::MessageBox::Icon::Info
				: genericUI::MessageBox::Icon::Warning,
			_success ? "Machine storage loaded" : "Machine storage unchanged",
			_message.toStdString(), getRmlComponent());
	}

	void Editor::choosePlusDriveImport()
	{
		choosePlusDriveFile(PlusDriveFileOperation::Import);
	}

	void Editor::choosePlusDriveExport()
	{
		choosePlusDriveFile(PlusDriveFileOperation::Export);
	}

	void Editor::choosePlusDriveFile(const PlusDriveFileOperation _operation)
	{
		if(m_model != md::MachineModel::Machinedrum)
			return;
		if(!jucePluginEditorLib::fileChooserFlow::tryBegin(m_storageImageFlow,
			StorageImageFlow::None, StorageImageFlow::Choosing))
		{
			showPlusDriveOperationResult(false,
				"Finish the open +Drive image dialog first.");
			return;
		}

		juce::File initial;
		const auto lastDirectory = getProcessor().getConfig().getValue(
			"mdPlusDriveImageLastDirectory");
		initial = lastDirectory.isNotEmpty()
			? juce::File(lastDirectory)
			: juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
		if(_operation != PlusDriveFileOperation::Import && initial.isDirectory())
			initial = initial.getChildFile("Machinedrum-PlusDrive.mdpd");

		const char* title = _operation == PlusDriveFileOperation::Import
			? "Import a sparse Machinedrum +Drive image"
			: "Export this project's Machinedrum +Drive";
		m_storageFileChooser = std::make_unique<juce::FileChooser>(
			title, initial, "*.mdpd;*.bin", true);
		const auto safeRoot =
			juce::Component::SafePointer<juceRmlUi::RmlComponent>(getRmlComponent());
		const std::function<void(const juce::FileChooser&)> completion =
			jucePluginEditorLib::fileChooserFlow::makeGuardedCompletion(
				safeRoot, &m_storageImageFlow, StorageImageFlow::Choosing,
				StorageImageFlow::None,
				[this, _operation](const juce::FileChooser& _chooser)
				{
					auto file = _chooser.getResult();
					if(file == juce::File())
						return;
					if(_operation != PlusDriveFileOperation::Import
						&& file.getFileExtension().isEmpty())
						file = file.withFileExtension(".mdpd");
					auto& config = getProcessor().getConfig();
					config.setValue("mdPlusDriveImageLastDirectory",
						file.getParentDirectory().getFullPathName());
					config.saveIfNeeded();
					if(_operation == PlusDriveFileOperation::Import)
					{
						if(file.existsAsFile())
							confirmPlusDriveImport(file);
						return;
					}
					auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(
						&getProcessor());
					if(!processor)
						return;
					juce::String result;
					const bool success = processor->exportPlusDriveImage(file, result);
					showPlusDriveOperationResult(success, result);
				});
		const auto flags = _operation == PlusDriveFileOperation::Import
			? juce::FileBrowserComponent::openMode
				| juce::FileBrowserComponent::canSelectFiles
			: juce::FileBrowserComponent::saveMode
				| juce::FileBrowserComponent::canSelectFiles
				| juce::FileBrowserComponent::warnAboutOverwriting;
		m_storageFileChooser->launchAsync(flags, completion);
	}

	void Editor::confirmPlusDriveImport(const juce::File& _file)
	{
		if(!jucePluginEditorLib::fileChooserFlow::tryBegin(m_storageImageFlow,
			StorageImageFlow::None, StorageImageFlow::AwaitingConfirmation))
			return;
		const auto safeRoot =
			juce::Component::SafePointer<juceRmlUi::RmlComponent>(getRmlComponent());
		const genericUI::MessageBox::Callback completion =
			jucePluginEditorLib::fileChooserFlow::makeGuardedCompletion(
				safeRoot, &m_storageImageFlow,
				StorageImageFlow::AwaitingConfirmation, StorageImageFlow::None,
				[this, file = _file](const genericUI::MessageBox::Result _answer)
				{
					if(_answer != genericUI::MessageBox::Result::Yes)
						return;
					auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(
						&getProcessor());
					if(!processor)
						return;
					juce::String result;
					const bool success = processor->importPlusDriveImage(file, result);
					showPlusDriveOperationResult(success, result);
				});
		genericUI::MessageBox::showYesNo(genericUI::MessageBox::Icon::Warning,
			"Replace project +Drive?",
			("Import '" + _file.getFileName()
				+ "'?\n\nThis replaces every +Drive Snapshot and sample bank in this plug-in instance, then reboots the Machinedrum. Export the current +Drive first if you need a separate recovery image.")
				.toStdString(), completion);
	}

	void Editor::resetPlusDrive()
	{
		if(!jucePluginEditorLib::fileChooserFlow::tryBegin(m_storageImageFlow,
			StorageImageFlow::None, StorageImageFlow::AwaitingConfirmation))
			return;
		const auto safeRoot =
			juce::Component::SafePointer<juceRmlUi::RmlComponent>(getRmlComponent());
		const genericUI::MessageBox::Callback completion =
			jucePluginEditorLib::fileChooserFlow::makeGuardedCompletion(
				safeRoot, &m_storageImageFlow,
				StorageImageFlow::AwaitingConfirmation, StorageImageFlow::None,
				[this](const genericUI::MessageBox::Result _answer)
				{
					if(_answer != genericUI::MessageBox::Result::Yes)
						return;
					auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(
						&getProcessor());
					if(!processor)
						return;
					juce::String result;
					const bool success = processor->resetPlusDrive(result);
					showPlusDriveOperationResult(success, result);
				});
		genericUI::MessageBox::showYesNo(genericUI::MessageBox::Icon::Warning,
			"Create blank +Drive?",
			"This connects a blank +Drive, erasing any existing +Drive Snapshots and sample banks in this plug-in instance, then reboots the Machinedrum. The firmware formats the blank drive during that boot. UW sample flash is not changed.",
			completion);
	}

	void Editor::rebootMachinedrum()
	{
		if(auto* const processor = dynamic_cast<AudioPluginAudioProcessor*>(&getProcessor()))
		{
			juce::String result;
			const bool success = processor->rebootMachinedrum(result);
			showPlusDriveOperationResult(success, result);
		}
	}

	std::string Editor::plusDriveStatusText() const
	{
		if(auto* const processor = dynamic_cast<const AudioPluginAudioProcessor*>(
			&getProcessor()))
			return processor->getPlusDrivePersistenceStatus().toStdString();
		return "PROJECT-OWNED +DRIVE";
	}

	void Editor::showPlusDriveOperationResult(const bool _success,
		const juce::String& _message)
	{
		genericUI::MessageBox::showOk(_success
				? genericUI::MessageBox::Icon::Info
				: genericUI::MessageBox::Icon::Warning,
			_success ? "+Drive operation complete" : "+Drive unchanged",
			_message.toStdString(), getRmlComponent());
	}

	std::optional<md::SysexImportProgress> Editor::getUserSysexProgress() const
	{
		return getProcessor().getPlugin().withDeviceLocked(
			[](synthLib::Device* const _device)
				-> std::optional<md::SysexImportProgress>
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device)
					return std::nullopt;
				return device->userSysexImportProgress();
			});
	}

	bool Editor::isUserSysexTransferActive() const
	{
		const auto progress = getUserSysexProgress();
		if(!progress)
			return false;
		return progress->state == md::MidiSysexTransferState::Queued
			|| progress->state == md::MidiSysexTransferState::NegotiatingTurbo
			|| progress->state == md::MidiSysexTransferState::WaitingForDevice
			|| progress->state == md::MidiSysexTransferState::Retrying
			|| progress->state == md::MidiSysexTransferState::WaitingForReceiveMode
			|| progress->state == md::MidiSysexTransferState::Sending
			|| progress->state == md::MidiSysexTransferState::Cancelling;
	}

	bool Editor::canCancelUserSysexTransfer() const
	{
		const auto progress = getUserSysexProgress();
		if(!progress)
			return false;
		return progress->state == md::MidiSysexTransferState::Queued
			|| progress->state == md::MidiSysexTransferState::NegotiatingTurbo
			|| progress->state == md::MidiSysexTransferState::WaitingForDevice
			|| progress->state == md::MidiSysexTransferState::Retrying
			|| progress->state == md::MidiSysexTransferState::WaitingForReceiveMode
			|| progress->state == md::MidiSysexTransferState::Sending;
	}

	std::string Editor::getUserSysexMenuText() const
	{
		const auto progress = getUserSysexProgress();
		if(!progress)
			return "Send SysEx File...";
		if(progress->state == md::MidiSysexTransferState::Cancelling)
			return "Cancelling SysEx Transfer...";
		if(progress->state == md::MidiSysexTransferState::Queued
			|| progress->state == md::MidiSysexTransferState::NegotiatingTurbo)
			return "Cancel SysEx Transfer - negotiating TurboMIDI...";
		if(progress->state == md::MidiSysexTransferState::WaitingForReceiveMode)
			return "Cancel SysEx Transfer - waiting for machine readiness...";
		if(progress->state == md::MidiSysexTransferState::WaitingForDevice)
			return "Cancel SysEx Transfer - waiting for sample acknowledgement...";
		if(progress->state == md::MidiSysexTransferState::Retrying)
			return "Cancel SysEx Transfer - retrying sample packet...";
		if(progress->state == md::MidiSysexTransferState::Sending)
		{
			const auto percent = progress->total == 0 ? size_t{0}
				: std::min<size_t>(100, (progress->sent * 100) / progress->total);
			return "Cancel SysEx Transfer... " + std::to_string(percent) + "%";
		}
		return "Send SysEx File...";
	}

	void Editor::cancelUserSysexTransfer()
	{
		const auto progress = getUserSysexProgress();
		if(!progress) return;
		std::vector<uint8_t> retiredPayload;
		const bool cancelled = getProcessor().getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->cancelUserSysexImport(progress->ticket, retiredPayload);
			});
		// retiredPayload is intentionally destroyed here, after withDeviceLocked()
		// has returned, so cancellation never frees file-sized storage on audio time.
		if(!cancelled)
			showUserSysexError("The transfer was no longer active.");
	}

	bool Editor::canResumeUserSysexTransfer() const
	{
		const auto progress = getUserSysexProgress();
		return progress && progress->state == md::MidiSysexTransferState::WaitingForReceiveMode;
	}

	void Editor::resumeUserSysexTransfer()
	{
		const auto progress = getUserSysexProgress();
		if(!progress) return;
		getProcessor().getPlugin().withDeviceLocked([&](synthLib::Device* base)
		{
			auto* device = dynamic_cast<md::Device*>(base);
			if(device) device->resumeUserSysexImport(progress->ticket, progress->transferId, progress->receiveStep, true);
		});
	}

	void Editor::chooseUserSysexFile()
	{
		if(m_sysexChooserOpen)
		{
			showUserSysexError("Finish the open SysEx file dialog first.");
			return;
		}
		if(isUserSysexTransferActive())
		{
			showUserSysexError("A SysEx file is already being sent.");
			return;
		}

		const auto ticket = getProcessor().getPlugin().withDeviceLocked(
			[](synthLib::Device* base) -> std::optional<md::SysexImportTicket>
			{
				auto* device = dynamic_cast<md::Device*>(base);
				return device ? device->beginUserSysexImport() : std::nullopt;
			});
		if(!ticket)
		{
			showUserSysexError("The machine is unavailable, restoring state, or already receiving a file. Try again when it is ready.");
			return;
		}
		m_sysexChooserOpen = true;
		launchUserSysexFileChooser(*ticket);
	}

	void Editor::launchUserSysexFileChooser(const md::SysexImportTicket& ticket)
	{

		auto& config = getProcessor().getConfig();
		juce::File initial(config.getValue("mdMmSysexLastDirectory"));
		if(!initial.isDirectory())
			initial = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);

		m_sysexFileChooser = std::make_unique<juce::FileChooser>(
			"Send SysEx file to the emulated machine", initial,
			"*.syx;*.SYX", true);
		const std::weak_ptr<void> lifetime = m_lifetimeToken;
		m_sysexFileChooser->launchAsync(
			juce::FileBrowserComponent::openMode
				| juce::FileBrowserComponent::canSelectFiles,
			[lifetime, this, ticket](const juce::FileChooser& _chooser)
			{
				if(lifetime.expired())
					return;
				m_sysexChooserOpen = false;
				const auto file = _chooser.getResult();
				if(file.existsAsFile())
					sendUserSysexFile(file, ticket);
			});
	}

	void Editor::sendUserSysexFile(const juce::File& _file, const md::SysexImportTicket& ticket)
	{
		const auto fileSize = _file.getSize();
		if(fileSize <= 0)
		{
			showUserSysexError("The selected file is empty.");
			return;
		}
		if(fileSize > static_cast<juce::int64>(md::g_midiSysexTransferMaxBytes))
		{
			showUserSysexError("The selected file is larger than the 8 MiB safety limit.");
			return;
		}

		juce::MemoryBlock fileData;
		if(!_file.loadFileAsData(fileData)
			|| fileData.getSize() != static_cast<size_t>(fileSize))
		{
			showUserSysexError("The selected file could not be read completely.");
			return;
		}

		const auto* const begin = static_cast<const uint8_t*>(fileData.getData());
		std::vector<uint8_t> bytes(begin, begin + fileData.getSize());
		md::MidiSysexStreamValidation validation{};
		auto prepared = md::prepareMidiSysexTransfer(std::move(bytes), m_model, &validation);
		if(!prepared)
		{
			showUserSysexError(md::midiSysexValidationMessage(validation));
			return;
		}
		auto transfer = std::make_shared<md::PreparedMidiSysexTransfer>(std::move(*prepared));
		if(m_model == md::MachineModel::Monomachine
			|| transfer->contains(md::MidiSysexMessageKind::SdsHeader))
		{
			const bool digiPro = transfer->firstKind() == md::MidiSysexMessageKind::DigiPro;
			const bool samples = m_model == md::MachineModel::Machinedrum;
			const std::weak_ptr<void> lifetime = m_lifetimeToken;
			m_sysexChooserOpen = true;
			genericUI::MessageBox::showYesNo(genericUI::MessageBox::Icon::Info,
				samples ? "Is Machinedrum ready to receive samples?" : "Is Monomachine ready to receive?",
				samples
					? "Sample transfers can overwrite existing ROM sample slots and stop the sequencer. Wait until booting and any CLEANING/LOADING display have finished.\n\nIs the machine ready now?"
					: digiPro
					? "This file contains DigiPRO waveforms. Open GLOBAL > FILE > DIGIPRO MGR > RECEIVE.\n\nDoes the display say WAITING?"
					: "This file contains kits, patterns, songs, or globals. Open GLOBAL > FILE > SYSEX RECV.\n\nDoes the display say WAITING?",
				[lifetime, this, transfer, ticket, file = _file](const genericUI::MessageBox::Result answer)
				{
					if(lifetime.expired()) return;
					m_sysexChooserOpen = false;
					if(answer == genericUI::MessageBox::Result::Yes)
						startUserSysexTransfer(transfer, file, ticket, true);
					else
					{
						std::vector<uint8_t> retired;
						getProcessor().getPlugin().withDeviceLocked([&](synthLib::Device* base)
						{
							if(auto* device = dynamic_cast<md::Device*>(base))
								device->cancelUserSysexImport(ticket, retired);
						});
					}
				});
			return;
		}
		startUserSysexTransfer(transfer, _file, ticket, false);
	}

	void Editor::startUserSysexTransfer(const std::shared_ptr<md::PreparedMidiSysexTransfer>& prepared,
		const juce::File& _file, const md::SysexImportTicket& ticket, bool receiveModeConfirmed)
	{

		using StartResult = md::SysexImportStartResult;
		const auto result = getProcessor().getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device) -> std::optional<StartResult>
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device)
					return std::nullopt;
				return device->startUserSysexImport(ticket, *prepared, receiveModeConfirmed);
			});

		if(result != StartResult::Started)
		{
			if(result == StartResult::StaleRequest)
				showUserSysexError("The machine, project state, or import request changed while the dialog was open. Choose the file again.");
			else if(result == StartResult::Restoring)
				showUserSysexError("Wait for project-state restoration to finish, then try again.");
			else if(result == StartResult::NotReady)
				showUserSysexError("Wait for the emulated machine to finish booting, then try again.");
			else if(result == StartResult::Initializing)
				showUserSysexError("Wait for first-run storage initialization and the automatic reboot to finish, then try again.");
			else if(result == StartResult::ConfirmationRequired)
				showUserSysexError("Confirm that the machine has finished booting and is in the required receive mode before sending this file.");
			else if(result == StartResult::WrongModel)
				showUserSysexError("This file was prepared for a different machine model.");
			else if(result == StartResult::Busy)
				showUserSysexError("Another SysEx transfer, recording or export is in progress. Wait for it to finish, then try again.");
			else
				showUserSysexError("The local emulated machine is not available.");
			return;
		}

		m_sysexTransferWasActive = true;
		m_sysexMonitoredTicket = ticket;
		m_sysexLastState = md::MidiSysexTransferState::Queued;
		m_sysexLastSent = 0;
		m_sysexLastServiceSerial = 0;
		m_sysexLastAdvanceMilliseconds = juce::Time::getMillisecondCounterHiRes();
		m_sysexStallWarningShown = false;
		auto& config = getProcessor().getConfig();
		config.setValue("mdMmSysexLastDirectory",
			_file.getParentDirectory().getFullPathName());
		config.saveIfNeeded();
	}

	void Editor::showUserSysexError(const juce::String& _message)
	{
		genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Warning,
			"SysEx file not sent", _message.toStdString(), getRmlComponent());
	}

	std::optional<md::SysexDumpExportProgress> Editor::getSysexDumpExportProgress() const
	{
		return getProcessor().getPlugin().withDeviceLocked(
			[](synthLib::Device* const _device) -> std::optional<md::SysexDumpExportProgress>
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device)
					return std::nullopt;
				return device->sysexDumpExportProgress();
			});
	}

	bool Editor::isSysexDumpExportRunning() const
	{
		const auto progress = getSysexDumpExportProgress();
		return progress && progress->state == md::SysexDumpExportState::Running;
	}

	void Editor::chooseSysexDumpExport(const md::SysexDumpScope _scope)
	{
		if(isSysexDumpExportRunning())
		{
			m_sysexDumpExportCancelled = true;
			getProcessor().getPlugin().withDeviceLocked([](synthLib::Device* const _device)
			{
				if(auto* const device = dynamic_cast<md::Device*>(_device))
					device->cancelSysexDumpExport();
			});
			return;
		}
		if(_scope != md::SysexDumpScope::CurrentKit)
		{
			startSysexDumpExport(_scope, false);
			return;
		}
		// A kit dump returns the kit as last saved. Including unsaved edits means
		// saving on the machine first, which overwrites the stored slot.
		const std::weak_ptr<void> lifetime = m_lifetimeToken;
		genericUI::MessageBox::showYesNo(genericUI::MessageBox::Icon::Question, "Include unsaved kit edits?",
			"The machine exports the current kit as it was last saved. To include unsaved changes, it can save the kit on the machine first, overwriting the stored kit in its slot, just like pressing SAVE KIT.\n\nSave the kit on the machine first?\n\nYes: save it, then export it with your edits.\nNo: export the last saved version without changing anything.",
			[lifetime, this](const genericUI::MessageBox::Result _answer)
			{
				if(!lifetime.expired())
					startSysexDumpExport(md::SysexDumpScope::CurrentKit, _answer == genericUI::MessageBox::Result::Yes);
			});
	}

	void Editor::startSysexDumpExport(const md::SysexDumpScope _scope, const bool _saveKitFirst)
	{
		if(isUserSysexTransferActive() || isSysexRecording())
		{
			showUserSysexError("Wait for the current SysEx transfer or recording to finish first.");
			return;
		}
		std::vector<uint8_t> storage;
		storage.reserve(md::g_midiSysexTransferMaxBytes);
		const bool started = getProcessor().getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->startSysexDumpExport(_scope, _saveKitFirst, storage);
			});
		if(!started)
		{
			genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Warning, "SysEx export not started",
				"The machine is unavailable, still booting or initializing its storage, restoring state, or busy with another SysEx transfer. Try again when it is ready.",
				getRmlComponent());
			return;
		}
		m_sysexDumpExportWasRunning = true;
		m_sysexDumpExportCancelled = false;
	}

	void Editor::serviceSysexDumpExport()
	{
		if(!m_sysexDumpExportWasRunning)
			return;
		const auto progress = getSysexDumpExportProgress();
		if(progress && progress->state == md::SysexDumpExportState::Running)
			return;
		m_sysexDumpExportWasRunning = false;

		auto bytes = std::make_shared<std::vector<uint8_t>>();
		md::MidiSysexRecordingStatus status;
		const bool stopped = getProcessor().getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->stopSysexRecording(*bytes, status);
			});
		if(!stopped || !progress)
		{
			showUserSysexError("The machine changed before the export finished.");
			return;
		}
		if(progress->state != md::SysexDumpExportState::Complete)
		{
			// The recording is released with bytes when this returns.
			if(m_sysexDumpExportCancelled)
				return;
			if(progress->failure == md::SysexDumpExportFailure::KitChanged)
			{
				const auto saved = juce::String(progress->slot + 1).paddedLeft('0', 2);
				showUserSysexError("The machine switched to a different kit while the current kit was being saved, so nothing was exported.\n\nKit "
					+ saved + " on the machine may now hold the other kit's settings. Check it, then export again.");
				return;
			}
			if(bytes->empty())
			{
				showUserSysexError("The machine did not answer the export request.");
				return;
			}
			status.truncated = true;
			confirmSysexRecordingSave(bytes, status);
			return;
		}

		const auto slot = progress->slot == 0xff ? juce::String() : juce::String(progress->slot + 1).paddedLeft('0', 2);
		const juce::String label = progress->scope == md::SysexDumpScope::CurrentKit ? "Kit " + slot
			: progress->scope == md::SysexDumpScope::CurrentPattern ? "Pattern " + slot : "All";
		// Same checks as a manual recording: lost output or a dump that does not parse asks before saving.
		confirmSysexRecordingSave(std::move(bytes), status, label);
	}

	std::optional<md::MidiSysexRecordingStatus> Editor::getSysexRecordingStatus() const
	{
		return getProcessor().getPlugin().withDeviceLocked(
			[](synthLib::Device* const _device) -> std::optional<md::MidiSysexRecordingStatus>
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				if(!device)
					return std::nullopt;
				return device->sysexRecordingStatus();
			});
	}

	bool Editor::isSysexRecording() const
	{
		const auto status = getSysexRecordingStatus();
		return status && status->recording;
	}

	std::string Editor::getSysexRecordingMenuText() const
	{
		const auto exportProgress = getSysexDumpExportProgress();
		if(exportProgress && exportProgress->state == md::SysexDumpExportState::Running)
			return "Cancel SysEx Export (" + std::to_string(exportProgress->done) + "/"
				+ std::to_string(exportProgress->total) + ")";
		const auto status = getSysexRecordingStatus();
		if(!status || !status->recording)
			return "Record SysEx to File...";
		if(status->interrupted)
			return "Stop SysEx Recording (interrupted)...";
		return "Stop SysEx Recording and Save... (" + std::to_string(status->messages)
			+ (status->messages == 1 ? " message)" : " messages)");
	}

	void Editor::startSysexRecording()
	{
		if(isUserSysexTransferActive())
		{
			showUserSysexError("Wait for the current SysEx file transfer to finish before recording.");
			return;
		}

		// Reserve the whole limit here so the audio thread only ever copies into it.
		std::vector<uint8_t> storage;
		storage.reserve(md::g_midiSysexTransferMaxBytes);
		const bool started = getProcessor().getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->startSysexRecording(storage);
			});
		if(!started)
		{
			genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Warning,
				"SysEx recording not started",
				"The machine is unavailable, restoring state, or busy with another SysEx transfer. Try again when it is ready.",
				getRmlComponent());
			return;
		}

		const std::string screen = m_model == md::MachineModel::Monomachine
			? "GLOBAL > FILE > SYSEX SEND" : "GLOBAL > SYSEX SEND";
		genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Info, "Recording SysEx",
			"Recording the machine's SysEx output. On the machine, open " + screen
				+ " and send what you want to save.\n\nWhen the display shows the transfer has finished, right-click and choose Stop SysEx Recording and Save.",
			getRmlComponent());
	}

	void Editor::stopSysexRecordingAndSave()
	{
		auto bytes = std::make_shared<std::vector<uint8_t>>();
		md::MidiSysexRecordingStatus status;
		const bool stopped = getProcessor().getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->stopSysexRecording(*bytes, status);
			});
		if(!stopped)
		{
			showUserSysexError("SysEx recording was no longer active.");
			return;
		}
		confirmSysexRecordingSave(bytes, status);
	}

	void Editor::confirmSysexRecordingSave(std::shared_ptr<std::vector<uint8_t>> _bytes,
		const md::MidiSysexRecordingStatus& _status, const juce::String& _label)
	{
		if(_bytes->empty())
		{
			genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Info, "Nothing recorded",
				_status.skipped
					? "The machine sent SysEx, but none of it was kit, pattern, song, global or sample data."
					: "The machine did not send any SysEx while recording.",
				getRmlComponent());
			return;
		}

		std::vector<md::MidiSysexMessage> messages;
		const auto validation = md::parseMidiSysexFile(*_bytes, m_model, &messages);
		if(validation == md::MidiSysexStreamValidation::Valid && !_status.truncated)
		{
			launchSysexRecordingSaveChooser(std::move(_bytes), _label);
			return;
		}

		std::string problem = _status.interrupted
			? "The machine was rebooted or replaced during the recording."
			: _status.truncated
			? "Some SysEx output was lost during the recording."
			: md::midiSysexValidationMessage(validation);
		const std::weak_ptr<void> lifetime = m_lifetimeToken;
		genericUI::MessageBox::showYesNo(genericUI::MessageBox::Icon::Warning, "Recording is incomplete",
			problem + "\n\nSending this file back to the machine may fail. Save it anyway?",
			[lifetime, this, bytes = std::move(_bytes), label = _label](const genericUI::MessageBox::Result _answer)
			{
				if(!lifetime.expired() && _answer == genericUI::MessageBox::Result::Yes)
					launchSysexRecordingSaveChooser(bytes, label);
			});
	}

	void Editor::launchSysexRecordingSaveChooser(std::shared_ptr<std::vector<uint8_t>> _bytes,
		const juce::String& _label)
	{
		auto& config = getProcessor().getConfig();
		juce::File folder(config.getValue("mdMmSysexLastDirectory"));
		if(!folder.isDirectory())
			folder = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
		const juce::String name = juce::String(m_model == md::MachineModel::Monomachine ? "Monomachine" : "Machinedrum")
			+ (_label.isEmpty() ? juce::String() : " " + _label)
			+ juce::Time::getCurrentTime().formatted(" %Y-%m-%d %H%M%S") + ".syx";

		m_sysexSaveChooser = std::make_unique<juce::FileChooser>(
			"Save recorded SysEx", folder.getChildFile(name), "*.syx;*.SYX", true);
		const std::weak_ptr<void> lifetime = m_lifetimeToken;
		m_sysexSaveChooser->launchAsync(
			juce::FileBrowserComponent::saveMode
				| juce::FileBrowserComponent::canSelectFiles
				| juce::FileBrowserComponent::warnAboutOverwriting,
			[lifetime, this, bytes = std::move(_bytes)](const juce::FileChooser& _chooser)
			{
				if(lifetime.expired())
					return;
				auto file = _chooser.getResult();
				if(file == juce::File())
					return;
				if(!file.hasFileExtension("syx"))
					file = file.withFileExtension("syx");
				if(!file.replaceWithData(bytes->data(), bytes->size()))
				{
					genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Warning, "SysEx file not saved",
						"Could not write " + file.getFullPathName().toStdString() + ".", getRmlComponent());
					return;
				}
				auto& config = getProcessor().getConfig();
				config.setValue("mdMmSysexLastDirectory", file.getParentDirectory().getFullPathName());
				config.saveIfNeeded();
			});
	}

	void Editor::serviceUserSysexProgress()
	{
		if(!m_sysexTransferWasActive)
			return;
		const auto progress = getUserSysexProgress();
		if(!progress || progress->ticket != m_sysexMonitoredTicket
			|| progress->stage == md::SysexImportStage::Invalidated)
		{
			m_sysexTransferWasActive = false;
			showUserSysexError("The machine, project state, or import request changed before this transfer completed. Previously imported data is not rolled back. Choose the file again if needed.");
			return;
		}
		if(progress && progress->state == md::MidiSysexTransferState::WaitingForReceiveMode
			&& (m_sysexReceivePromptId != progress->transferId || m_sysexReceivePromptStep != progress->receiveStep))
		{
			m_sysexReceivePromptId = progress->transferId;
			m_sysexReceivePromptStep = progress->receiveStep;
			const juce::String screen = progress->receiveKind == md::MidiSysexMessageKind::DigiPro
				? "GLOBAL > FILE > DIGIPRO MGR > RECEIVE" : "GLOBAL > FILE > SYSEX RECV";
			const juce::String message = m_model == md::MachineModel::Machinedrum
				? "The samples have been acknowledged, but Machinedrum may still be CLEANING/LOADING. Close this message and wait for that display to finish. Then right-click and choose Resume SysEx Transfer to send the rest of this file, or cancel the remaining transfer."
				: "The next part of this file needs " + screen
					+ ". Close this message, leave the previous receive screen, and open that screen. "
					"When the display says WAITING, right-click and choose Resume SysEx Transfer. "
					"You can also cancel the remaining transfer.";
			genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Info,
				"SysEx transfer paused", message.toStdString(), getRmlComponent());
		}
		if(progress && (progress->state == md::MidiSysexTransferState::Queued
			|| progress->state == md::MidiSysexTransferState::NegotiatingTurbo
			|| progress->state == md::MidiSysexTransferState::WaitingForDevice
			|| progress->state == md::MidiSysexTransferState::Retrying
			|| progress->state == md::MidiSysexTransferState::WaitingForReceiveMode
			|| progress->state == md::MidiSysexTransferState::Sending
			|| progress->state == md::MidiSysexTransferState::Cancelling))
		{
			const auto now = juce::Time::getMillisecondCounterHiRes();
			if(progress->serviceSerial != m_sysexLastServiceSerial
				|| progress->state != m_sysexLastState || progress->sent != m_sysexLastSent)
			{
				m_sysexLastServiceSerial = progress->serviceSerial;
				m_sysexLastState = progress->state;
				m_sysexLastSent = progress->sent;
				m_sysexLastAdvanceMilliseconds = now;
				m_sysexStallWarningShown = false;
			}
			else if(!m_sysexStallWarningShown
				&& now - m_sysexLastAdvanceMilliseconds >= 5000.0)
			{
				m_sysexStallWarningShown = true;
				genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Warning,
					"SysEx transfer paused",
					"The host has not advanced the emulated MIDI port for five seconds. "
					"Resume audio processing and disable plug-in bypass/suspension, or "
					"right-click the instrument to cancel the transfer.",
					getRmlComponent());
			}
			return;
		}

		m_sysexTransferWasActive = false;
		std::vector<uint8_t> retiredPayload;
		(void)getProcessor().getPlugin().withDeviceLocked(
			[&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				return device && device->retireUserSysexImport(progress->ticket, retiredPayload);
			});
		// Destruction remains outside the device lock and therefore outside any
		// interval in which it can block the real-time process callback.
		if(progress && progress->state == md::MidiSysexTransferState::Complete)
		{
			juce::String message = "Every byte reached the emulated MIDI input. "
				"Check the machine display for the firmware's import result.";
			if(progress->acknowledgedSamples != 0)
				message += "\n\nThe device acknowledged " + juce::String(progress->acknowledgedSamples)
					+ " complete sample(s). Wait for any CLEANING/LOADING display to finish.";
			if(progress->fallbackCount != 0)
				message += "\n\nTurboMIDI was unavailable, so the transfer completed at standard MIDI speed.";
			genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Info,
				"SysEx delivery complete", message.toStdString(), getRmlComponent());
		}
		else if(progress && progress->state == md::MidiSysexTransferState::Failed)
		{
			const auto error = progress->error;
			genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Warning,
				"SysEx transfer stopped", error == md::MidiSysexTransferError::DeviceCancelled
				? "The machine cancelled the sample transfer. Check its display and available sample memory. Data already imported is not rolled back."
				: error == md::MidiSysexTransferError::ReplyTimedOut
					? "The machine did not finish waiting for the sample transfer. The transfer was stopped; previously imported data is not rolled back."
					: "The sample transfer could not obtain a reliable acknowledgement. It was stopped. Previously imported data is not rolled back.", getRmlComponent());
		}
		else if(progress && progress->state == md::MidiSysexTransferState::Cancelled)
		{
			genericUI::MessageBox::showOk(genericUI::MessageBox::Icon::Info,
				"SysEx transfer cancelled",
				"The sender stopped the transfer and terminated any partial message. Previously imported data is not rolled back.",
				getRmlComponent());
		}
		else
		{
			showUserSysexError(
				"The emulated machine changed before the transfer completed. Please try again.");
		}
	}

	void Editor::createMasterVolume()
	{
		m_masterVolume = findChild<juceRmlUi::ElemKnob>("encMaster", false);
		if(!m_masterVolume)
			return;

		m_masterVolume->setMinValue(0.0f);
		m_masterVolume->setMaxValue(1.0f);
		m_masterVolume->setEndless(false);
		m_masterVolume->setValue(
			std::clamp(getProcessor().getOutputGain(), 0.0f, 1.0f), false);

		juceRmlUi::EventListener::Add(m_masterVolume, Rml::EventId::Change,
			[this](Rml::Event&)
			{
				getProcessor().setOutputGain(std::clamp(
					juceRmlUi::ElemValue::getValue(m_masterVolume), 0.0f, 1.0f));
			});
	}

	void Editor::configureEncoder(juceRmlUi::ElemKnob* const _knob,
		const md::PanelEncoder _encoder, float& _last, float& _accum)
	{
		if(!_knob)
			return;

		// Shift belongs to the MD/MM panel-hold gesture. Keep normal drag speed
		// while it is down; Command/Ctrl remains the fine-adjustment modifier.
		_knob->SetAttribute("speedScaleShift", 1.0f);
		if(const auto packet = md::panelEncoderPressPacket(getModel(), _encoder))
		{
			_knob->SetAttribute("speedScaleAlt", 1.0f);
			_knob->SetAttribute("title", "Drag to turn; Alt/Option-click to press; Alt/Option-drag to press and turn");
			juceRmlUi::EventListener::Add(_knob, Rml::EventId::Mousedown,
				[this, _knob, packet](Rml::Event& _event)
				{
					releaseEncoderPress();
					if(m_encoderPress.begin(packet,
						juceRmlUi::helper::getMouseButton(_event) == juceRmlUi::MouseButton::Left
							&& !juceRmlUi::helper::isContextMenu(_event),
						juceRmlUi::helper::getKeyModAlt(_event)))
					{
						// Suppress LCD hit targets immediately, before firmware has time
						// to draw the held-value overlay on the next presentation tick.
						m_lcdInteractionInputChanged = true;
						updateLcdInteractionState();
						m_pressedEncoder = _knob;
						_knob->SetClass("encoderPressed", true);
						const auto combined = m_panelRows.press(*packet);
						(void)sendPanelEvent(combined.row, combined.mask);
					}
				});
		}
		_knob->setMinValue(0.0f);
		_knob->setMaxValue(g_encoderRange);
		_knob->setEndless(true);
		_knob->setValue(g_encoderRange * 0.5f, false);	// no spurious Change at init
		_last = g_encoderRange * 0.5f;
		_accum = 0.0f;

		juceRmlUi::EventListener::Add(_knob, Rml::EventId::Change,
			[this, _knob, _encoder, &_last, &_accum](Rml::Event&)
			{
				onEncoderChanged(_knob, _encoder, _last, _accum);
			});
	}

	void Editor::onEncoderChanged(juceRmlUi::ElemKnob* const _knob,
		const md::PanelEncoder _encoder, float& _last, float& _accum)
	{
		if(!_knob)
			return;

		const float v = juceRmlUi::ElemValue::getValue(_knob);

		float delta = v - _last;

		// unwrap across the endless range boundary
		if(delta > g_encoderRange * 0.5f)
			delta -= g_encoderRange;
		else if(delta < -g_encoderRange * 0.5f)
			delta += g_encoderRange;

		_last = v;

		// accumulate fractional movement into whole detents
		_accum += delta;
		const int steps = static_cast<int>(_accum);

		if(steps == 0)
			return;

		_accum -= static_cast<float>(steps);

		emitEncoderSteps(_encoder, steps);
	}

	void Editor::createPanelMidi()
	{
		// Panel MIDI presses keys and turns encoders itself. The editor only shows
		// it: knobs turn along, and held keys light up (updatePanelMidiPresentation).
		getPanelMidiService().getDriver().setEncoderTurnedHandler(
			[this](const md::PanelEncoder _encoder, const int _steps)
			{
				turnKnobForPanelMidi(_encoder, _steps);
			});
		m_midiHeldControls.reset();
		m_midiEncoderPushMask = 0;
	}

	panelMidi::Service& Editor::getPanelMidiService() const
	{
		return dynamic_cast<AudioPluginAudioProcessor&>(getProcessor()).getPanelMidi();
	}

	uint8_t Editor::getMachineBaseChannel() const
	{
		return m_controller.getAutomationBaseChannel();
	}

	// Turns the on-screen knob without a Change event: panel MIDI has already sent
	// the steps. Moving the remembered value too keeps the next mouse drag from
	// sending this turn again.
	void Editor::turnKnobForPanelMidi(const md::PanelEncoder _encoder, const int _steps)
	{
		juceRmlUi::ElemKnob* knob = nullptr;
		float* last = nullptr;
		if(_encoder == md::PanelEncoder::Level)
		{
			knob = m_levelEncoder;
			last = &m_levelLast;
		}
		else if(_encoder == md::PanelEncoder::SoundSelection)
		{
			knob = m_soundEncoder;
			last = &m_soundLast;
		}
		else if(static_cast<size_t>(_encoder) < m_encoders.size())
		{
			knob = m_encoders[static_cast<size_t>(_encoder)];
			last = &m_encLast[static_cast<size_t>(_encoder)];
		}
		if(!knob)
			return;

		auto value = std::fmod(knob->getValue() + static_cast<float>(_steps), g_encoderRange);
		if(value < 0.0f)
			value += g_encoderRange;
		knob->setValue(value, false);
		*last = value;
	}

	// Shows keys and encoder switches held from panel MIDI as pressed. A key the
	// mouse also holds is left to the mouse.
	void Editor::updatePanelMidiPresentation()
	{
		const auto& driver = getPanelMidiService().getDriver();

		for(const auto& binding : m_panelButtonBindings)
		{
			const auto index = static_cast<size_t>(binding.control);
			if(index >= m_midiHeldControls.size())
				continue;
			const bool held = driver.isHeld(binding.control);
			if(held == m_midiHeldControls.test(index))
				continue;
			m_midiHeldControls.set(index, held);

			const bool mouseHolds = m_shiftPanelLatch.contains(binding.control)
				|| std::any_of(m_activePanelButtons.begin(), m_activePanelButtons.end(),
					[&](const ActivePanelButton& _active) { return _active.button == binding.button; });
			if(binding.button && !mouseHolds)
				juceRmlUi::ElemButton::setChecked(binding.button, held);
		}

		uint8_t pushMask = 0;
		for(size_t i = 0; i < m_encoders.size(); ++i)
			if(driver.isPushHeld(static_cast<md::PanelEncoder>(i)))
				pushMask = static_cast<uint8_t>(pushMask | (1u << i));
		if(pushMask == m_midiEncoderPushMask)
			return;

		for(size_t i = 0; i < m_encoders.size(); ++i)
		{
			const auto bit = static_cast<uint8_t>(1u << i);
			if(m_encoders[i] && ((pushMask ^ m_midiEncoderPushMask) & bit) != 0 && m_encoders[i] != m_pressedEncoder)
				m_encoders[i]->SetClass("encoderPressed", (pushMask & bit) != 0);
		}
		m_midiEncoderPushMask = pushMask;
		// A held switch is an input of the LCD classifier, as with the mouse press.
		m_lcdInteractionInputChanged = true;
	}

	void Editor::emitEncoderSteps(const md::PanelEncoder _encoder, const int _steps) const
	{
		const auto command = md::panelEncoderCommand(getModel(), _encoder);
		if(!command || _steps == 0)
			return;
		const auto argument = static_cast<uint8_t>(_steps > 0 ? 0x01 : 0xff);
		const auto count = std::min(std::abs(_steps), g_encoderBurstCap);
		for(int step = 0; step < count; ++step)
			(void)sendPanelEvent(*command, argument);
	}

	void Editor::createLeds()
	{
		for(uint32_t i=0; i<16; ++i)
		{
			m_stepLeds[i] = findChild("stepLed" + std::to_string(i), false);
			m_drumLeds[i] = findChild("drumLed" + std::to_string(i), false);
		}

		if(getModel() == md::MachineModel::Monomachine)
		{
			// Monomachine uses a separate active-low LED-bank layout.
			const struct { const char* id; uint8_t bank; uint8_t bit; } leds[] =
			{
				{ "mmPageLed0", 0x25, 4 }, { "mmPageLed1", 0x25, 5 },
				{ "mmPageLed2", 0x25, 6 }, { "mmPageLed3", 0x25, 7 },
				{ "mmPageLed4", 0x26, 0 }, { "mmPageLed5", 0x26, 1 },
				{ "mmPageLed6", 0x26, 2 },
				{ "mmBankGroupAD", 0x26, 3 }, { "mmBankGroupEH", 0x26, 4 },
				{ "stPattern", 0x26, 5 }, { "stSong", 0x26, 6 },
				{ "mmTempoLed", 0x26, 7 },
				{ "mmRecordLed", 0x27, 0 },
				{ "mmTrigAmp", 0x27, 1 }, { "mmTrigFilter", 0x27, 2 },
				{ "mmTrigLfo", 0x27, 3 },
				{ "mmTrackPage0", 0x27, 4 }, { "mmTrackPage1", 0x27, 5 },
				{ "mmTrackPage2", 0x27, 6 }, { "mmTrackPage3", 0x27, 7 },
			};
			static_assert(std::size(leds) == 20);
			for(size_t i = 0; i < std::size(leds); ++i)
				m_mmPanelLeds[i] = { findChild(leds[i].id, false), leds[i].bank, leds[i].bit };
			return;
		}

		const std::pair<const char*, md::FrontPanel::StatusLed> status[] =
		{
			{ "stPattern", md::FrontPanel::StatusLed::Pattern   },
			{ "stSong",    md::FrontPanel::StatusLed::Song      },
			{ "stSynth",   md::FrontPanel::StatusLed::Synthesis },
			{ "stFx",      md::FrontPanel::StatusLed::Effects   },
			{ "stRoute",   md::FrontPanel::StatusLed::Routing   },
		};
		static_assert(std::size(status) == std::tuple_size_v<decltype(m_statusLeds)>);

		for(size_t i=0; i<m_statusLeds.size(); ++i)
			m_statusLeds[i] = { findChild(status[i].first, false), static_cast<uint8_t>(status[i].second) };

		const std::pair<const char*, md::FrontPanel::ModeLed> mode[] =
		{
			{ "ledClassic",  md::FrontPanel::ModeLed::Classic     },
			{ "ledExtended", md::FrontPanel::ModeLed::Extended    },
			{ "ledBankAD",   md::FrontPanel::ModeLed::BankGroupAD },
			{ "ledBankEH",   md::FrontPanel::ModeLed::BankGroupEH },
			{ "ledRecord",   md::FrontPanel::ModeLed::Record      },
			{ "ledTempo",    md::FrontPanel::ModeLed::Tempo       },
		};
		static_assert(std::size(mode) == std::tuple_size_v<decltype(m_mdModeLeds)>);

		for(size_t i=0; i<m_mdModeLeds.size(); ++i)
			m_mdModeLeds[i] = { findChild(mode[i].first, false), static_cast<uint8_t>(mode[i].second) };

		const RawLedElem pages[] =
		{
			{ findChild("mdPatternPage0", false), 0x22, 0 },
			{ findChild("mdPatternPage1", false), 0x22, 1 },
			{ findChild("mdPatternPage2", false), 0x22, 2 },
			{ findChild("mdPatternPage3", false), 0x23, 6 },
		};
		static_assert(std::size(pages) == std::tuple_size_v<decltype(m_mdPageLeds)>);
		std::copy(std::begin(pages), std::end(pages), m_mdPageLeds.begin());
	}

	bool Editor::updateLeds()
	{
		if(!m_frontPanelSnapshotValid || !m_ledPresentation.valid()
			|| !m_ledsChanged)
			return false;

		const auto isMonomachine = getModel() == md::MachineModel::Monomachine;
		const auto lit = [this](const uint8_t _bank, const uint8_t _bit)
		{
			return m_ledPresentation.isLit(_bank, _bit);
		};

		for(uint32_t i=0; i<16; ++i)
		{
			if(!m_stepLeds[i])
				continue;
			if(isMonomachine)
			{
				const auto bank = static_cast<uint8_t>(
					md::FrontPanel::g_firstLedBank + (i >> 2));
				const auto color = md::FrontPanel::decodeMonomachineStepLedColor(
					m_ledPresentation.getLedBankRaw(bank), i & 3);
				m_stepLeds[i]->SetClass("green", color == md::FrontPanel::LedColor::Green);
				m_stepLeds[i]->SetClass("red", color == md::FrontPanel::LedColor::Red);
				m_stepLeds[i]->SetClass("yellow", color == md::FrontPanel::LedColor::Yellow);
			}
			else
				m_stepLeds[i]->SetClass("lit", lit(
					static_cast<uint8_t>(0x20 + (i >> 3)),
					static_cast<uint8_t>(i & 7)));
		}

		if(isMonomachine)
		{
			const struct { uint8_t greenBank, greenBit, redBank, redBit; } tracks[] =
			{
				{ 0x25, 0, 0x25, 1 }, { 0x25, 2, 0x25, 3 },
				{ 0x24, 0, 0x24, 1 }, { 0x24, 2, 0x24, 3 },
				{ 0x24, 4, 0x24, 5 }, { 0x24, 6, 0x24, 7 },
			};
			for(size_t i = 0; i < std::size(tracks); ++i)
			{
				if(!m_drumLeds[i])
					continue;
				const bool green = lit(tracks[i].greenBank, tracks[i].greenBit);
				const bool red = lit(tracks[i].redBank, tracks[i].redBit);
				m_drumLeds[i]->SetClass("green", green && !red);
				m_drumLeds[i]->SetClass("red", red && !green);
				m_drumLeds[i]->SetClass("yellow", green && red);
			}
			for(const auto& led : m_mmPanelLeds)
			{
				if(led.elem)
					led.elem->SetClass("lit", lit(led.bank, led.bit));
			}
			m_ledsChanged = false;
			return true;
		}

		for(uint32_t i=0; i<16; ++i)
		{
			if(m_drumLeds[i])
				m_drumLeds[i]->SetClass("lit", lit(
					static_cast<uint8_t>(0x24 + (i >> 3)),
					static_cast<uint8_t>(i & 7)));
		}

		for(const auto& s : m_statusLeds)
		{
			if(s.elem)
				s.elem->SetClass("lit", lit(0x22, s.bit));
		}

		for(const auto& m : m_mdModeLeds)
		{
			if(m.elem)
				m.elem->SetClass("lit", lit(0x23, m.bit));
		}

		for(const auto& page : m_mdPageLeds)
		{
			if(page.elem)
				page.elem->SetClass("lit", lit(page.bank, page.bit));
		}
		m_ledsChanged = false;
		return true;
	}

	void Editor::readLcdColours(Rml::Element& _area)
	{
		// A skin may colour the display on its LCD element (#lcdArea): image-color is the backlight
		// (unlit pixels), color the lit pixels. Only properties the skin sets count, never inherited text colour.
		// Read once: switching skins creates a new editor.
		const auto read = [&_area](const char* _name) -> uint32_t
		{
			const auto* prop = _area.GetLocalProperty(_name);
			if(!prop)
				return 0;
			const auto c = prop->Get<Rml::Colourb>(_area.GetCoreInstance());
			return juce::Colour(c.red, c.green, c.blue, c.alpha).getARGB() | 0xff000000;
		};
		m_skinLcdOff = read("image-color");
		m_skinLcdOn = read("color");
	}
	void Editor::paintLcd(const juce::Image& _target, juce::Graphics& _g) const
	{
		const auto isMonomachine = getModel() == md::MachineModel::Monomachine;
		const auto lcdOff = m_skinLcdOff ? m_skinLcdOff : isMonomachine ? g_mmLcdOff : g_mdLcdOff;
		const auto lcdOn = m_skinLcdOn ? m_skinLcdOn : isMonomachine ? g_mmLcdOn : g_mdLcdOn;

		// The skin's display surround need not have the framebuffer's 2:1 aspect.
		// Keep spare space the LCD background colour instead of stretching pixels.
		_g.fillAll(juce::Colour(lcdOff));
		if(!m_frontPanelSnapshotValid)
			return;

		const auto& fp = m_frontPanelSnapshot;

		juce::Image lcd(juce::Image::ARGB, md::FrontPanel::g_lcdWidth, md::FrontPanel::g_lcdHeight, false);

		{
			const juce::Image::BitmapData bd(lcd, juce::Image::BitmapData::writeOnly);

			for(uint32_t y=0; y<md::FrontPanel::g_lcdHeight; ++y)
			{
				for(uint32_t x=0; x<md::FrontPanel::g_lcdWidth; ++x)
					bd.setPixelColour(x, y, juce::Colour(fp.getLcdPixel(x, y) ? lcdOn : lcdOff));
			}
		}

		_g.setImageResamplingQuality(juce::Graphics::lowResamplingQuality);
		if(m_pixelPerfectPanel && m_pixelPerfectPanel->paintLcd(lcd, _g))
			return;
		auto paintSize = m_lcdCanvas ? m_lcdCanvas->getPaintSize()
			: Rml::Vector2i(_target.getWidth(), _target.getHeight());
		if(paintSize.x <= 0 || paintSize.y <= 0)
			paintSize = {_target.getWidth(), _target.getHeight()};
		const auto viewport = lcdInteraction::Viewport::create(
			paintSize.x, paintSize.y, paintSize.x, paintSize.y,
			false);
		const auto content = viewport.contentInPaintSpace();
		_g.drawImage(lcd, juce::Rectangle<float>(static_cast<float>(content.x),
			static_cast<float>(content.y), static_cast<float>(content.width),
			static_cast<float>(content.height)));
	}

	void Editor::timerCallback(const int _timerId)
	{
		if(_timerId == g_panelTimerId)
		{
			servicePanelQueue();
			return;
		}
		if(_timerId != g_presentationTimerId)
			return;

		const auto nowMilliseconds = juce::Time::getMillisecondCounterHiRes();
		// Reconcile non-native holds and focus without starting a press from
		// keys used in another window or application.
		const auto modifiers = juce::ModifierKeys::getCurrentModifiersRealtime();
		releaseInactivePanelKeys(modifiers);
		if(m_encoderPress.active() && (!modifiers.isAltDown() || !modifiers.isLeftButtonDown()))
			releaseEncoderPress();
		// Some plugin hosts can lose the modifier key-up when focus changes. Poll
		// native state as a fail-safe so no panel row remains held indefinitely.
		if(!m_shiftPanelLatch.empty() && !modifiers.isShiftDown())
			releasePanelButtonGestures();

		const auto hadFrontPanelSnapshot = m_frontPanelSnapshotValid;
		updatePanelMidiPresentation();
		m_frontPanelSnapshotValid = refreshFrontPanelState(nowMilliseconds);
		if(hadFrontPanelSnapshot && !m_frontPanelSnapshotValid)
			m_lcdInteractionInputChanged = true;
		serviceUserSysexProgress();
		serviceSysexDumpExport();
		serviceBoardTracks();
		// Closed, the board only shows the panel's button to it once the bridge runs, so the bridge, read under the
		// device lock, is looked at twice a second.
		const auto boardWanted = getProcessor().getConfig().getBoolValue("sequencerViewOpen", false);
		if(m_sequencerView && (m_sequencerView->isOpen() || boardWanted || nowMilliseconds >= m_boardCheckAt))
		{
			m_boardCheckAt = nowMilliseconds + 500.0;
			// Open a board left open last time once the bridge runs on its firmware.
			const auto bridge = getRamBridge();
			if(!m_sequencerView->isOpen() && boardWanted && bridge && bridge->isAvailable())
				m_sequencerView->setOpen(true);
			m_sequencerView->tick(bridge, nowMilliseconds);
		}
		if(m_lcdInteractionInputChanged)
			updateLcdInteractionState();

		if(m_lcdCanvas && m_lcdChanged)
			m_lcdCanvas->repaint();

		// SetClass mutates the Rml DOM but does not wake its renderer. Without this,
		// LED state is correct in the DOM while the pixels on screen can remain stale
		// until an unrelated repaint (normally up to 500 ms later).
		if(updateLeds())
			if(auto* rml = getRmlComponent())
				// These class changes are resolved in the next RmlUi update. Avoid
				// asking the software fallback to rasterize three unchanged frames.
				rml->enqueueUpdateOnce();
	}

}
