// The pattern board in the real editor on the real firmware: open it, then click, double-click, drag and scroll in it
// through RmlUi, and check what lands in the emulated machine's RAM: trigs, locks on one track and on several, and kit
// values, which go through the plugin's parameters; the patterns: another one shown, edited and lengthened while the
// machine plays its own, then launched. Built once per product, as each links its own skin:
// mdSequencerViewFirmwareTest reads GEARMULATOR_MD_FIRMWARE_BIN, mmSequencerViewFirmwareTest
// GEARMULATOR_MM_FIRMWARE_BIN. With GEARMULATOR_SEQUENCER_SNAPSHOT_DIR set, the board is also painted to
// <dir>/board_<md|mm>.png.
#include "mdController.h"
#include "mdEditor.h"
#include "mdPluginEditorState.h"
#include "mdPluginProcessor.h"
#include "mdSequencerView.h"

#include "juceRmlUi/juceRmlComponent.h"
#include "juceRmlUi/rmlElemCanvas.h"
#include "juceRmlUi/rmlInterfaces.h"

#include "RmlUi/Core/Context.h"
#include "RmlUi/Core/ElementDocument.h"

#include "mdLib/mddevice.h"
#include "mdLib/mdhardware.h"
#include "mdLib/mdpanel.h"
#include "synthLib/romLoader.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace mdJucePlugin
{
	struct SequencerViewTestAccess
	{
		static SequencerView& view(Editor& _editor)
		{
			if(!_editor.m_sequencerView)
				throw std::runtime_error("editor did not create its pattern board");
			return *_editor.m_sequencerView;
		}
		static std::shared_ptr<md::RamBridge> bridge(const Editor& _editor) { return _editor.getRamBridge(); }
		static void serviceBoardTracks(Editor& _editor) { _editor.serviceBoardTracks(); }
		static const SequencerModel& model(const SequencerView& _view) { return _view.m_model; }
		static Rml::Element& board(SequencerView& _view) { return *_view.m_board; }
		static juceRmlUi::ElemCanvas& canvas(SequencerView& _view) { return *_view.m_canvas; }
		static Rml::Element& openButton(SequencerView& _view) { return *_view.m_openButton; }
		static void tick(SequencerView& _view, const std::shared_ptr<md::RamBridge>& _bridge, const double _now)
		{
			_view.tick(_bridge, _now);
		}
		static void paintInto(SequencerView& _view, juce::Image& _image, juce::Graphics& _g)
		{
			_view.paint(_image, _g);
		}
	};
}

namespace
{
	using mdJucePlugin::SequencerModel;
	using mdJucePlugin::SequencerViewTestAccess;

	constexpr int g_blockSize = 512;

	void require(const bool _condition, const std::string& _message)
	{
		if(!_condition)
			throw std::runtime_error(_message);
	}

	mdJucePlugin::AudioPluginAudioProcessor::EphemeralConfig isolatedConfig()
	{
		mdJucePlugin::AudioPluginAudioProcessor::EphemeralConfig config;
		config.deviceHomePath = std::string{};	// no user storage is loaded or written
		return config;
	}

	class Machine
	{
	public:
		explicit Machine(const md::MachineModel _model)
			: m_processor(_model, isolatedConfig(), false), m_audio(2, g_blockSize)
		{
			m_processor.setForceSoftwareRendererForSession(true);
			static_cast<juce::AudioProcessor&>(m_processor).prepareToPlay(48000.0, g_blockSize);
		}

		~Machine()
		{
			static_cast<juce::AudioProcessor&>(m_processor).releaseResources();
		}

		mdJucePlugin::AudioPluginAudioProcessor& processor() { return m_processor; }

		void process(const int _blocks)
		{
			for(int i = 0; i < _blocks; ++i)
			{
				m_audio.clear();
				m_midi.clear();
				static_cast<juce::AudioProcessor&>(m_processor).processBlock(m_audio, m_midi);
			}
		}

		void seconds(const double _seconds) { process(static_cast<int>(_seconds * 48000.0 / g_blockSize)); }

		template<typename F> auto withDevice(F&& _f)
		{
			return m_processor.getPlugin().withDeviceLocked([&](synthLib::Device* const _device)
			{
				auto* const device = dynamic_cast<md::Device*>(_device);
				require(device != nullptr, "processor has no MD/MM device");
				return _f(*device);
			});
		}

		md::RamKitView readKit()
		{
			return withDevice([&](md::Device& _device)
			{
				md::RamKitView kit;
				md::MicrocontrollerRamBridgeMemory memory(_device.getHardware().getUC());
				_device.getRamBridge()->readKit(memory, kit);
				return kit;
			});
		}

		md::RamPatternView readPattern(const int _pattern)
		{
			return withDevice([&](md::Device& _device)
			{
				md::RamPatternView view;
				md::MicrocontrollerRamBridgeMemory memory(_device.getHardware().getUC());
				const auto& bridge = *_device.getRamBridge();
				bridge.readPattern(memory, _pattern, view);
				// As the bridge publishes it: with the working kit and the tempo.
				bridge.readKit(memory, view.kit);
				view.tempo = bridge.readTempo(memory);
				return view;
			});
		}

		int readMutes()
		{
			return withDevice([&](md::Device& _device)
			{
				md::MicrocontrollerRamBridgeMemory memory(_device.getHardware().getUC());
				return static_cast<int>(_device.getRamBridge()->readMutes(memory));
			});
		}

		void boot()
		{
			for(int waited = 0;; waited += 20)
			{
				require(waited < 60 * 48000 / g_blockSize, "firmware did not become ready");
				process(20);
				if(withDevice([](md::Device& _device)
					{
						return _device.getHardware().isFirmwareMidiReady() && _device.getRamBridge()->isAvailable();
					}))
					break;
			}
		}

		// What the controller's timer does in the plugin; a test without a message loop runs it itself.
		void serviceController()
		{
			dynamic_cast<mdJucePlugin::Controller&>(m_processor.getController()).processPendingMidiMessages();
		}

		// Kit edits go out as the plugin's parameters, which wait for the firmware's global and kit settings.
		void synchronize()
		{
			auto& controller = dynamic_cast<mdJucePlugin::Controller&>(m_processor.getController());
			for(int waited = 0; !controller.isAutomationSynchronized(); ++waited)
			{
				require(waited < 12000, "plugin did not synchronize with the firmware");
				process(1);
				if(waited % 8 == 0)
					controller.processPendingMidiMessages();
			}
		}

	private:
		mdJucePlugin::AudioPluginAudioProcessor m_processor;
		juce::AudioBuffer<float> m_audio;
		juce::MidiBuffer m_midi;
	};

	class Board
	{
	public:
		Board(Machine& _machine, mdJucePlugin::Editor& _editor, Rml::Context& _context)
			: m_machine(_machine), m_editor(_editor), m_context(_context)
			, m_view(SequencerViewTestAccess::view(_editor))
		{
		}

		const SequencerModel& model() const { return SequencerViewTestAccess::model(m_view); }
		mdJucePlugin::SequencerView& view() { return m_view; }

		// What the editor's presentation timer does, with the machine running in between.
		void settle(const int _ticks = 8)
		{
			for(int i = 0; i < _ticks; ++i)
			{
				m_machine.process(2);
				m_machine.serviceController();
				m_now += 16.0;
				SequencerViewTestAccess::tick(m_view, SequencerViewTestAccess::bridge(m_editor), m_now);
				m_context.Update();
			}
		}

		Rml::Vector2f point(const float _x, const float _y)
		{
			auto& canvas = SequencerViewTestAccess::canvas(m_view);
			const auto offset = canvas.GetAbsoluteOffset(Rml::BoxArea::Content);
			const auto size = canvas.GetBox().GetSize(Rml::BoxArea::Content);
			return {offset.x + _x / model().width() * size.x, offset.y + _y / model().height() * size.y};
		}

		Rml::Vector2f centre(const SequencerModel::Rect& _r) { return point(_r.x + _r.w / 2, _r.y + _r.h / 2); }

		void down(const Rml::Vector2f _p, const int _modifiers = 0)
		{
			m_context.ProcessMouseMove(static_cast<int>(_p.x), static_cast<int>(_p.y), _modifiers);
			m_context.ProcessMouseButtonDown(0, _modifiers);
		}

		void up(const int _modifiers = 0) { m_context.ProcessMouseButtonUp(0, _modifiers); }

		void move(const Rml::Vector2f _p) { m_context.ProcessMouseMove(static_cast<int>(_p.x), static_cast<int>(_p.y), 0); }

		void wheel(const Rml::Vector2f _p, const float _units)
		{
			move(_p);
			m_context.ProcessMouseWheel(Rml::Vector2f(0.0f, _units), 0);
		}

		// Two clicks at one place within half a second are a double click to RmlUi, so a test that clicks twice in
		// one place means it, and clicks elsewhere in between otherwise.
		void click(const Rml::Vector2f _p, const int _modifiers = 0)
		{
			down(_p, _modifiers);
			up(_modifiers);
		}

		void key(const Rml::Input::KeyIdentifier _key, const int _modifiers)
		{
			m_context.ProcessKeyDown(_key, _modifiers);
			m_context.ProcessKeyUp(_key, _modifiers);
		}

		void doubleClick(const Rml::Vector2f _p)
		{
			click(_p);
			click(_p);
		}

		void drag(const Rml::Vector2f _from, const Rml::Vector2f _to, const int _modifiers = 0)
		{
			down(_from, _modifiers);
			constexpr int moves = 24;
			for(int i = 1; i <= moves; ++i)
			{
				const auto t = static_cast<float>(i) / moves;
				m_context.ProcessMouseMove(static_cast<int>(_from.x + (_to.x - _from.x) * t),
					static_cast<int>(_from.y + (_to.y - _from.y) * t), _modifiers);
			}
			up(_modifiers);
		}

	private:
		Machine& m_machine;
		mdJucePlugin::Editor& m_editor;
		Rml::Context& m_context;
		mdJucePlugin::SequencerView& m_view;
		double m_now = 0.0;
	};

	const md::RamLockRow* findRow(const md::RamPatternView& _view, const int _track, const int _param)
	{
		for(int r = 0; r < _view.rowCount; ++r)
			if(_view.rows[static_cast<size_t>(r)].track == _track && _view.rows[static_cast<size_t>(r)].param == _param)
				return &_view.rows[static_cast<size_t>(r)];
		return nullptr;
	}

	bool trig(const md::RamPatternView& _view, const int _track, const int _step)
	{
		return (_view.trigs[static_cast<size_t>(_track)] >> _step & 1) != 0;
	}

	void run(const md::MachineModel _model, const std::string& _name)
	{
		const bool mm = _model == md::MachineModel::Monomachine;
		Machine machine(_model);
		machine.boot();
		machine.seconds(mm ? 12.0 : 15.0);
		machine.synchronize();

		auto& editorState = static_cast<mdJucePlugin::PluginEditorState&>(
			machine.processor().getOrCreateEditorState());
		auto* const editor = dynamic_cast<mdJucePlugin::Editor*>(editorState.getEditor());
		require(editor != nullptr, "processor did not create the editor");
		auto* const component = editor->getRmlComponent();
		require(component && component->getContext() && component->getDocument(), "editor has no document");
		juceRmlUi::RmlInterfaces::ScopedAccess access(*component);
		auto& context = *component->getContext();
		context.Update();

		// The menu entry is enabled on this firmware; the board opens over the panel, at its size.
		require(editor->isSequencerViewAvailable(), "board not available on the supported firmware");
		auto* const body = component->getDocument();
		const auto ratio = context.GetDensityIndependentPixelRatio();
		const auto panelSize = body->GetBox().GetSize(Rml::BoxArea::Content);
		editor->setSequencerViewOpen(true);
		require(editor->isSequencerViewOpen(), "board did not open");
		Board board(machine, *editor, context);
		board.settle(12);
		const auto boardSize = SequencerViewTestAccess::board(board.view()).GetBox().GetSize(Rml::BoxArea::Content);
		require(body->GetBox().GetSize(Rml::BoxArea::Content) == panelSize, "opening the board resized the body");
		require(std::abs(boardSize.x - panelSize.x) < 1.0f && std::abs(boardSize.y - panelSize.y) < 1.0f,
			"board does not cover the panel");

		const auto& model = board.model();
		require(model.hasView(), "board shows no pattern");
		const auto pattern = model.view().pattern;
		std::cout << "  " << SequencerModel::patternName(pattern) << ", " << model.steps() << " steps, kit \""
			<< model.kitName() << "\", track 1 " << model.trackName(0) << '\n';
		require(model.trackName(0).rfind("Track", 0) != 0, "track 1's machine is not named");

		// A double click adds a trig and a second one takes it away, on the first track after track 1 with four free
		// steps in a row.
		int track = -1, run = -1;
		for(int tr = 1; tr < model.tracks() && run < 0; ++tr)
			for(int s = 0; s + 3 < model.steps() && run < 0; ++s)
				if(!model.trig(tr, s) && !model.trig(tr, s + 1) && !model.trig(tr, s + 2) && !model.trig(tr, s + 3))
				{
					track = tr;
					run = s;
				}
		require(run >= 0, "no track has four free steps in a row");
		const auto cell = [&](const int _track, const int _step) { return board.centre(model.cell(_track, _step)); };
		const auto rowPoint = [&](const int _track, const float _x)
		{
			return board.point(_x, model.rowTop(_track) + model.rowHeight() / 2);
		};
		board.doubleClick(cell(track, run));
		board.settle();
		require(trig(machine.readPattern(pattern), track, run) && model.trig(track, run), "double click added no trig");
		board.doubleClick(cell(track, run));
		board.settle();
		require(!trig(machine.readPattern(pattern), track, run) && !model.trig(track, run),
			"second double click did not remove it");
		for(int s = run; s <= run + 3; ++s)
		{
			board.doubleClick(cell(track, s));
			board.settle(2);
		}
		board.settle();
		{
			const auto view = machine.readPattern(pattern);
			for(int s = run; s <= run + 3; ++s)
				require(trig(view, track, s), "no trig on step " + std::to_string(s + 1));
			if(mm)
			{
				// A new MM trig takes the note of the trig before it on its track.
				const auto& notes = view.notes[static_cast<size_t>(track)];
				const auto note = notes[static_cast<size_t>(run)];
				require(note != 0xff && notes[static_cast<size_t>(run + 1)] == note, "MM note of a new trig");
				std::cout << "  new trigs on track " << track + 1 << " carry note " << static_cast<int>(note) << '\n';
			}
		}

		// A drag along the track sweeps all four into the selection; there is no selected track besides.
		board.drag(cell(track, run), cell(track, run + 3));
		board.settle(2);
		require(model.pickedSteps(track) == std::vector<int>{run, run + 1, run + 2, run + 3}
			&& model.linked() == std::vector<int>{track}, "sweep did not select the four trigs");

		// The sliders icon opens the track's choice; volume goes on as a lane, with its slider at the lane's end, and
		// the track opens with it. Then volume's group's toggle, beside solo, shows its page.
		const auto volume = mm ? 13 : 17;
		const auto menuItem = [&](const int _param) -> SequencerModel::MenuItem
		{
			for(const auto& c : model.menuColumns())
				for(const auto& item : c.items)
					if(item.param == _param)
						return item;
			throw std::runtime_error("menu has no parameter " + std::to_string(_param));
		};
		// A point beside the open menu, on the board.
		const auto outsideMenu = [&]
		{
			const auto r = model.menuRect();
			return board.point(r.x > 30.0f ? r.x - 20.0f : r.right() + 20.0f, r.y + 4.0f);
		};
		board.click(rowPoint(track, model.choiceX()));
		board.settle(2);
		require(model.menuOpen() && model.menuTrack() == track, "sliders did not open the menu");
		board.click(board.centre(menuItem(volume).row));
		board.settle(2);
		board.click(outsideMenu());
		board.settle(2);
		require(!model.menuOpen(), "a click outside did not close the menu");
		const auto volumePage = volume / SequencerModel::g_groupSize;
		board.click(board.centre(model.pageToggleRect(track, volumePage)));
		board.settle(2);
		const auto laneOf = [&](const int _track, const int _param)
		{
			const auto& lanes = model.lanes(_track);
			const auto it = std::find(lanes.begin(), lanes.end(), static_cast<uint8_t>(_param));
			return it == lanes.end() ? -1 : static_cast<int>(it - lanes.begin());
		};
		const auto lane = laneOf(track, volume);
		require(model.trackView(track).open && lane >= 0, "volume lane not shown");
		// A lane's slider, at the lane's end; and a slider in one of the track's pages.
		const auto slider = [&](const int _track, const int _param)
		{
			const auto r = model.sliderRect(_track, laneOf(_track, _param));
			require(!r.empty(), "no slider for the lane");
			return board.centre(r);
		};
		const auto pageSlider = [&](const int _track, const int _param)
		{
			for(const auto& page : model.pages(_track))
				for(const auto& k : page.sliders)
					if(k.param == _param)
						return board.centre(k.rect);
			throw std::runtime_error("no page slider for parameter " + std::to_string(_param));
		};
		require(model.trackView(track).pages == std::vector<uint8_t>{static_cast<uint8_t>(volumePage)},
			"volume's page not shown");

		// Dragging the volume slider moves all four selected trigs by the same amount.
		const auto base = model.base(track, volume);
		require(base >= 0, "no kit volume");
		const auto dir = base > 100 ? -1 : 1;
		const auto locks = [&](const int _track, const int _step)
		{
			const auto* row = findRow(machine.readPattern(pattern), _track, volume);
			return row ? static_cast<int>(row->values[static_cast<size_t>(_step)]) : 0xff;
		};
		const auto dragSlider = [&](const Rml::Vector2f _from, const int _units)
		{
			// Across, the slider's width is the whole range.
			const auto dp = SequencerModel::g_sliderWidth / SequencerModel::g_maxValue * static_cast<float>(_units);
			board.drag(_from, {_from.x + std::round(dp * ratio), _from.y});
			board.settle();
		};
		const auto sliderDrag = [&](const int _track, const int _param, const int _units)
		{
			dragSlider(slider(_track, _param), _units);
		};
		const auto lockedNow = [&]
		{
			std::vector<int> v;
			for(int s = run; s <= run + 3; ++s)
				v.push_back(locks(track, s));
			return v;
		};
		const auto beforeDrag = lockedNow();
		sliderDrag(track, volume, 10 * dir);
		const auto vb = base + 10 * dir;
		for(int s = run; s <= run + 3; ++s)
			require(std::abs(locks(track, s) - vb) <= 1, "slider drag: step " + std::to_string(s + 1) + " locked to "
				+ std::to_string(locks(track, s)) + ", not " + std::to_string(vb));
		std::cout << "  slider drag locked four trigs to " << locks(track, run) << " (kit " << base << ")\n";

		// With GEARMULATOR_SEQUENCER_SNAPSHOT_DIR set, the board is painted to <dir>/board_<md|mm><_suffix>.png at 2x.
		const auto snapshot = [&](const std::string& _suffix)
		{
			const auto* dir = std::getenv("GEARMULATOR_SEQUENCER_SNAPSHOT_DIR");
			if(!dir || !*dir)
				return;
			auto& canvas = SequencerViewTestAccess::canvas(board.view());
			const auto size = canvas.GetBox().GetSize(Rml::BoxArea::Content);
			juce::Image image(juce::Image::ARGB, static_cast<int>(size.x * 2), static_cast<int>(size.y * 2), true);
			{
				juce::Graphics g(image);
				g.addTransform(juce::AffineTransform::scale(2.0f));
				SequencerViewTestAccess::paintInto(board.view(), image, g);
			}
			const auto file = juce::File(dir).getChildFile("board_" + std::string(mm ? "mm" : "md") + _suffix + ".png");
			file.deleteFile();
			juce::FileOutputStream out(file);
			require(out.openedOk() && juce::PNGImageFormat().writeImageToStream(image, out), "snapshot not written");
			std::cout << "  snapshot " << file.getFullPathName() << '\n';
		};

		// Undo puts the four locks back as they were before the drag and redo as it left them; so do the keys.
		const auto afterDrag = lockedNow();
		require(model.canUndo() && !model.canRedo(), "the drag is not one step to undo");
		board.click(board.centre(model.undoButton()));
		board.settle();
		require(lockedNow() == beforeDrag, "undo did not put the locks back");
		board.click(board.centre(model.redoButton()));
		board.settle();
		require(lockedNow() == afterDrag, "redo did not lock them again");
		board.key(Rml::Input::KI_Z, Rml::Input::KM_META);
		board.settle();
		require(lockedNow() == beforeDrag, "Cmd+Z did not undo");
		board.key(Rml::Input::KI_Z, Rml::Input::KM_META | Rml::Input::KM_SHIFT);
		board.settle();
		require(lockedNow() == afterDrag, "Cmd+Shift+Z did not redo");
		// A trig taken away and brought back by undo keeps its lock.
		board.doubleClick(cell(track, run));
		board.settle();
		require(!trig(machine.readPattern(pattern), track, run), "a double click did not take the trig away");
		board.click(board.centre(model.undoButton()));
		board.settle();
		require(trig(machine.readPattern(pattern), track, run) && locks(track, run) == afterDrag[0],
			"undo did not bring the trig back with its lock");
		std::cout << "  undo and redo, by button and key, put the locks back and on again; a trig comes back locked\n";

		// Copy and paste: the four locked trigs, pasted at four empty steps, locks and all. Then, that undone, a drag
		// moves them there instead, and undo brings them back.
		int free = -1;
		for(int s = 0; s + 3 < model.steps() && free < 0; ++s)
		{
			auto empty = s > run + 3 || s + 3 < run;
			for(int k = 0; k < 4; ++k)
				empty = empty && !trig(machine.readPattern(pattern), track, s + k);
			if(empty)
				free = s;
		}
		require(free >= 0, "no four empty steps to paste to");
		const auto pickFour = [&]
		{
			board.click(cell(track, run));
			board.click(cell(track, run + 3), Rml::Input::KM_SHIFT);
			board.settle(2);
			require(model.picked().size() == 4, "a shift click did not pick the four trigs");
		};
		const auto landedAt = [&](const int _at)
		{
			const auto view = machine.readPattern(pattern);
			for(int k = 0; k < 4; ++k)
				if(!trig(view, track, _at + k) || locks(track, _at + k) != afterDrag[static_cast<size_t>(k)])
					return false;
			return true;
		};
		const auto goneFrom = [&](const int _at)
		{
			const auto view = machine.readPattern(pattern);
			for(int k = 0; k < 4; ++k)
				if(trig(view, track, _at + k))
					return false;
			return true;
		};
		pickFour();
		board.key(Rml::Input::KI_C, Rml::Input::KM_META);
		board.click(cell(track, free));
		board.settle(2);
		snapshot("_cursor");
		board.key(Rml::Input::KI_V, Rml::Input::KM_META);
		board.settle();
		require(landedAt(free) && landedAt(run), "the paste did not land with its locks");
		require(model.picked().size() == 4 && model.picked().front().step == free, "the pasted trigs are not picked");
		board.key(Rml::Input::KI_Z, Rml::Input::KM_META);
		board.settle();
		require(goneFrom(free) && landedAt(run), "undo did not take the paste away");
		pickFour();
		board.drag(cell(track, run), cell(track, free));
		board.settle();
		require(landedAt(free) && goneFrom(run), "the drag did not move the trigs with their locks");
		board.key(Rml::Input::KI_Z, Rml::Input::KM_META);
		board.settle();
		require(landedAt(run) && goneFrom(free), "undo did not move them back");
		std::cout << "  copy, paste and a drag move four trigs with their locks to step " << free + 1 << "; undo puts them back\n";

		// Marks: the toggle after the page toggles shows them. A drag across slide's row sets four steps; undo takes
		// them away. On the MD, swing's switch plays the pattern's steps for every track.
		board.click(board.centre(model.pageToggleRect(track, model.marksGroup())));
		board.settle(2);
		require(model.marksHeight(track) > 0, "the marks toggle showed no marks");
		const auto slideRow = mm ? 3 : 1;
		require(model.markFlag(slideRow) == SequencerModel::Mark::Slide, "slide's row");
		const auto slides = [&]
		{
			const auto v = machine.readPattern(pattern);
			return mm ? v.mmTrigs[static_cast<size_t>(md::RamMmTrig::Slide)][static_cast<size_t>(track)]
				: md::effectiveFlags(v, md::RamFlag::Slide, track);
		};
		const auto slidesBefore = slides();
		int s0 = 0;
		while(s0 + 3 < model.steps() && (slidesBefore >> s0 & 0xf) != 0)
			++s0;
		require(s0 + 3 < model.steps(), "no four steps without slide");
		snapshot("_marks_before");
		board.drag(board.centre(model.markCell(track, slideRow, s0)), board.centre(model.markCell(track, slideRow, s0 + 3)));
		board.settle();
		const auto four = 0xfull << s0;
		require(slides() == (slidesBefore | four) && model.mark(track, s0 + 3, SequencerModel::Mark::Slide),
			"the drag did not set slide on four steps");
		snapshot("_marks");
		board.key(Rml::Input::KI_Z, Rml::Input::KM_META);
		board.settle();
		require(slides() == slidesBefore, "undo did not take the slides away");
		if(!mm)
		{
			const auto allOn = [&] { return (machine.readPattern(pattern).flagsAllOn >> 2 & 1) != 0; };
			const auto was = allOn();
			board.click(board.centre(model.markAllRect(track, 2)));
			board.settle();
			require(allOn() != was && model.markAll(SequencerModel::Mark::Swing) != was, "swing's switch did not change");
			board.click(board.centre(model.markAllRect(track, 2)));
			board.settle();
			require(allOn() == was, "swing's switch did not change back");
		}
		std::cout << "  marks: a drag set slide on steps " << s0 + 1 << " to " << s0 + 4 << " and undo cleared them\n";
		if(mm)
		{
			// The trig's parts. A drag across filter's row over empty steps places filter trigs alone, as trig select
			// does on the machine: hollow cells. Taking amp away from a full trig leaves its filter and LFO. Undo puts
			// both back.
			using Mark = SequencerModel::Mark;
			const auto block = [&](const md::RamMmTrig _block)
			{
				const auto v = machine.readPattern(pattern);
				return _block == md::RamMmTrig::Amp ? v.trigs[static_cast<size_t>(track)]
					: v.mmTrigs[static_cast<size_t>(_block)][static_cast<size_t>(track)];
			};
			const auto any = [&]
			{
				return block(md::RamMmTrig::Amp) | block(md::RamMmTrig::Filter) | block(md::RamMmTrig::Lfo)
					| block(md::RamMmTrig::Note);
			};
			const auto before = any();
			const auto filtersBefore = block(md::RamMmTrig::Filter);
			int e0 = 0;
			while(e0 + 1 < model.steps() && (before >> e0 & 3) != 0)
				++e0;
			int full = -1;
			for(int s = 0; s < model.steps() && full < 0; ++s)
				if(model.trig(track, s) && !model.partial(track, s))
					full = s;
			require(e0 + 1 < model.steps() && full >= 0, "no two empty steps, or no full trig, on the track");
			require(model.markFlag(1) == Mark::Filter && model.markFlag(0) == Mark::Amp, "the parts' rows");
			board.drag(board.centre(model.markCell(track, 1, e0)), board.centre(model.markCell(track, 1, e0 + 1)));
			board.settle();
			const auto two = 3ull << e0;
			require(block(md::RamMmTrig::Filter) == (filtersBefore | two) && (block(md::RamMmTrig::Amp) & two) == 0
				&& (block(md::RamMmTrig::Note) & two) == 0, "the drag did not place filter trigs alone");
			require(model.trig(track, e0) && model.partial(track, e0), "the board does not show the filter trig");
			// A double click in the notes lane gives it a note, and only that, as holding its trig and pressing Right.
			const auto noteByte = [&] { return machine.readPattern(pattern).notes[static_cast<size_t>(track)][static_cast<size_t>(e0)]; };
			const auto n = model.noteLow(track) + 2;
			require(noteByte() == 0xff, "the filter trig has a note already");
			board.doubleClick(board.point(model.stepX(e0) + model.stepWidth() / 2, model.noteY(track, n)
				+ SequencerModel::g_semitone / 2));
			board.settle();
			require(noteByte() == n && block(md::RamMmTrig::Filter) == (filtersBefore | two)
				&& (block(md::RamMmTrig::Amp) & two) == 0 && (block(md::RamMmTrig::Note) & two) == 0
				&& model.note(track, e0) == n && model.partial(track, e0), "the note did not go on the filter trig alone");
			board.click(board.centre(model.markCell(track, 0, full)));
			board.settle();
			require(!(block(md::RamMmTrig::Amp) >> full & 1) && (block(md::RamMmTrig::Filter) >> full & 1)
				&& (block(md::RamMmTrig::Lfo) >> full & 1) && model.partial(track, full), "amp was not taken away");
			snapshot("_parts");
			board.key(Rml::Input::KI_Z, Rml::Input::KM_META);
			board.settle();
			require((block(md::RamMmTrig::Amp) >> full & 1) && !model.partial(track, full), "undo did not put amp back");
			board.key(Rml::Input::KI_Z, Rml::Input::KM_META);
			board.settle();
			require(noteByte() == 0xff && block(md::RamMmTrig::Filter) == (filtersBefore | two),
				"undo did not take the note away and keep the filter trig");
			board.key(Rml::Input::KI_Z, Rml::Input::KM_META);
			board.settle();
			require(any() == before, "undo did not take the filter trigs away");
			std::cout << "  parts: filter alone on steps " << e0 + 1 << " and " << e0 + 2 << ", note " << n << " on step "
				<< e0 + 1 << ", amp off step " << full + 1 << ", all undone\n";
		}

		// In the lane, a drag on one picked trig sets it alone.
		const auto laneX = [&](const int _step) { return model.stepX(_step) + model.stepWidth() / 2; };
		const auto laneY = [&](const int _value) { return model.laneValueY(model.laneTop(track, lane), _value); };
		board.click(cell(track, run + 1));
		board.settle(2);
		require(model.picked() == std::vector<SequencerModel::Trig>{{track, run + 1}}, "click did not pick one trig");
		board.drag(board.point(laneX(run + 1), laneY(locks(track, run + 1))), board.point(laneX(run + 1), laneY(30)));
		board.settle();
		const auto inner = model.laneTravel() * ratio;
		const auto tolerance = static_cast<int>(std::ceil(SequencerModel::g_maxValue / inner)) + 1;
		const auto v1 = locks(track, run + 1);
		require(std::abs(v1 - 30) <= tolerance, "lane drag locked " + std::to_string(v1) + ", not 30");
		require(locks(track, run) == locks(track, run + 2) && locks(track, run + 2) == locks(track, run + 3)
			&& std::abs(locks(track, run) - vb) <= 1, "lane drag moved other trigs");
		std::cout << "  lane drag locked one trig to " << v1 << '\n';

		// Shift-click picks from there to the last; the slider then moves all three, keeping their spread.
		board.click(cell(track, run + 3), Rml::Input::KeyModifier::KM_SHIFT);
		board.settle(2);
		require(model.pickedSteps(track) == std::vector<int>{run + 1, run + 2, run + 3}, "shift-click range");
		const auto before = locks(track, run + 2);
		sliderDrag(track, volume, -5);
		require(std::abs(locks(track, run + 1) - (v1 - 5)) <= 1 && std::abs(locks(track, run + 2) - (before - 5)) <= 1
			&& locks(track, run + 3) == locks(track, run + 2) && std::abs(locks(track, run) - vb) <= 1,
			"slider drag on a range");

		// Three trigs picked and locked, with the pointer over one segment.
		board.move(board.point(laneX(run + 2), laneY(locks(track, run + 2))));
		board.settle(1);
		require(model.hover().kind == SequencerModel::HitKind::Lane && model.hover().step == run + 2,
			"no hover on the lane segment");
		snapshot("");

		// A double click in the lane on a picked trig clears the lock on all of them; on the slider, on the picked.
		board.doubleClick(board.point(laneX(run + 2), laneY(locks(track, run + 2))));
		board.settle();
		require(locks(track, run + 1) == 0xff && locks(track, run + 2) == 0xff && locks(track, run + 3) == 0xff
			&& locks(track, run) != 0xff, "lane double click did not clear the picked trigs' locks");
		board.click(cell(track, run));
		board.settle(2);
		require(model.picked() == std::vector<SequencerModel::Trig>{{track, run}}, "click did not pick the first trig");
		board.doubleClick(slider(track, volume));
		board.settle();
		require(locks(track, run) == 0xff, "slider double click did not clear the lock");

		// With no trig selected a slider turns the kit's value, through the plugin's parameter, as on the machine.
		int empty = -1;
		for(int s = model.steps() - 1; s >= 0 && empty < 0; --s)
			if(!model.trig(track, s))
				empty = s;
		require(empty >= 0, "no empty step on the track");
		board.click(cell(track, empty));
		board.settle(2);
		require(model.picked().empty() && model.linked().empty(), "a click on an empty step did not clear");
		const auto kitBefore = static_cast<int>(machine.readKit().params[static_cast<size_t>(track)][volume]);
		require(kitBefore == base, "kit volume in RAM is not the board's");
		// From the page's slider, this time.
		dragSlider(pageSlider(track, volume), 6 * dir);
		board.settle(20);
		const auto kitAfter = static_cast<int>(machine.readKit().params[static_cast<size_t>(track)][volume]);
		require(std::abs(kitAfter - (base + 6 * dir)) <= 1, "slider drag set the kit volume to " + std::to_string(kitAfter)
			+ ", not " + std::to_string(base + 6 * dir));
		require(model.base(track, volume) == kitAfter && locks(track, run) == 0xff, "kit edit left a lock or a stale view");
		std::cout << "  kit volume " << kitBefore << " -> " << kitAfter << '\n';

		// Two tracks picked by name: the menu chooses for both, and the slider turns both kits.
		// The other track needs a free step for a trig of its own below.
		int other = -1;
		for(int t = 1; t < model.tracks() && other < 0; ++t)
			for(int s = 0; s < model.steps() && other < 0 && t != track; ++s)
				if(!model.trig(t, s))
					other = t;
		require(other >= 0, "no other track has a free step");
		board.click(rowPoint(track, 50.0f));
		board.click(rowPoint(other, 50.0f), Rml::Input::KeyModifier::KM_META);
		board.settle(2);
		require(model.linked() == std::vector<int>{std::min(track, other), std::max(track, other)}, "two tracks by name");
		board.click(rowPoint(other, model.choiceX()));
		board.settle(2);
		require(model.menuTracks().size() == 2, "menu is not for both tracks");
		if(!model.menuShows(volume))
			board.click(board.centre(menuItem(volume).row));
		board.move(board.centre(menuItem(volume).row));
		board.settle(2);
		snapshot("_menu");
		board.click(outsideMenu());
		board.settle(2);
		require(laneOf(other, volume) >= 0 && laneOf(track, volume) >= 0, "the menu did not give both tracks volume");
		const auto kitA = model.base(track, volume), kitB = model.base(other, volume);
		const auto both = std::max(kitA, kitB) > 110 ? -1 : 1;
		sliderDrag(track, volume, 8 * both);
		board.settle(20);
		const auto kit = machine.readKit();
		require(std::abs(kit.params[static_cast<size_t>(track)][volume] - (kitA + 8 * both)) <= 1
			&& std::abs(kit.params[static_cast<size_t>(other)][volume] - (kitB + 8 * both)) <= 1,
			"linked slider did not turn both kits");
		std::cout << "  linked kit volumes " << kitA << ", " << kitB << " -> "
			<< static_cast<int>(kit.params[static_cast<size_t>(track)][volume]) << ", "
			<< static_cast<int>(kit.params[static_cast<size_t>(other)][volume]) << '\n';

		// Trigs picked on both tracks: one drag locks both.
		int otherStep = -1;
		for(int s = 0; s < model.steps() && otherStep < 0; ++s)
			if(!model.trig(other, s))
				otherStep = s;
		require(otherStep >= 0, "no free step on the other track");
		board.doubleClick(cell(other, otherStep));
		board.settle();
		require(model.trig(other, otherStep), "no trig added on the other track");
		board.click(cell(track, run));
		board.click(cell(other, otherStep), Rml::Input::KeyModifier::KM_META);
		board.settle(2);
		require(model.picked().size() == 2, "two trigs on two tracks not picked");
		const auto startA = model.value(track, run, volume), startB = model.value(other, otherStep, volume);
		sliderDrag(track, volume, -7 * both);
		require(std::abs(locks(track, run) - (startA - 7 * both)) <= 1
			&& std::abs(locks(other, otherStep) - (startB - 7 * both)) <= 1, "linked slider did not lock both trigs");
		std::cout << "  linked locks " << locks(track, run) << ", " << locks(other, otherStep) << '\n';

		// Alt on an arrow opens every track; once they outgrow the board it scrolls under the wheel.
		board.click(rowPoint(0, 8.0f), Rml::Input::KeyModifier::KM_ALT);
		board.settle(2);
		for(int t = 0; t < model.tracks(); ++t)
			require(model.trackView(t).open, "alt-click left track " + std::to_string(t + 1) + " closed");
		if(model.maxScroll() > 0)
		{
			board.wheel(board.point(300.0f, 300.0f), 2.0f);
			board.settle(2);
			require(model.scroll() > 0, "wheel did not scroll the board");
			snapshot("_open");
			std::cout << "  scrolled " << model.scroll() << " of " << model.maxScroll() << " dp\n";
		}
		else
			require(mm, "sixteen open tracks fit the board");
		board.wheel(board.point(300.0f, 300.0f), -100.0f);
		board.settle(2);
		require(model.scroll() == 0, "wheel did not scroll back");
		board.click(rowPoint(0, 8.0f), Rml::Input::KeyModifier::KM_ALT);
		board.settle(2);
		require(!model.trackView(0).open && model.scroll() == 0, "alt-click did not close every track");

		// What the tracks show goes to the processor as it changes and is saved with the project; a project that is
		// loaded brings its own back.
		board.click(rowPoint(track, 8.0f));
		board.settle(2);
		SequencerViewTestAccess::serviceBoardTracks(*editor);
		const auto saved = board.view().saveTracks();
		require(!saved.empty() && machine.processor().getBoardTracks() == saved, "the processor has not the board's view");
		{
			juce::MemoryBlock state;
			static_cast<juce::AudioProcessor&>(machine.processor()).getStateInformation(state);
			const std::string bytes(static_cast<const char*>(state.getData()), state.getSize());
			require(bytes.find("SEQV") != std::string::npos && bytes.find(saved) != std::string::npos,
				"the project does not hold the board's view");
		}
		const auto restored = std::to_string(other) + " 1 " + std::to_string(volume) + " -\n";
		machine.processor().restoreBoardTracks(restored);
		SequencerViewTestAccess::serviceBoardTracks(*editor);
		require(!model.trackView(track).open && model.trackView(other).open
			&& model.lanes(other) == std::vector<uint8_t>{static_cast<uint8_t>(volume)},
			"a loaded project's view did not reach the board");
		board.click(rowPoint(other, 8.0f));
		board.settle(2);
		SequencerViewTestAccess::serviceBoardTracks(*editor);
		require(!model.trackView(other).open && machine.processor().getBoardTracks() == std::to_string(other) + " 0 "
			+ std::to_string(volume) + " -\n", "closing a track did not reach the processor");
		std::cout << "  board view saved and restored\n";

		// Mute and solo reach the machine as its own mutes: a solo mutes every other track, and ending it puts back
		// what was muted.
		const auto all = (1 << model.tracks()) - 1;
		require(machine.readMutes() == 0, "a track is muted already");
		board.click(board.centre(model.muteRect(other)));
		board.settle(20);
		require(machine.readMutes() == 1 << other && model.muted(other) && model.silent(other),
			"mute did not reach the machine");
		board.click(board.centre(model.soloRect(track)));
		board.settle(20);
		require(machine.readMutes() == (all & ~(1 << track)) && model.soloed(track), "solo did not mute the rest");
		snapshot("_solo");
		board.click(board.centre(model.soloRect(track)));
		board.settle(20);
		require(machine.readMutes() == 1 << other && model.muted(other) && !model.soloed(track),
			"ending the solo did not put the mutes back");
		board.click(board.centre(model.muteRect(other)));
		board.settle(20);
		require(machine.readMutes() == 0 && !model.silent(other) && !model.mutesPending(),
			"unmute did not reach the machine");
		std::cout << "  mute and solo on the machine\n";

		if(mm)
		{
			// The notes lane: a note dragged up two semitones moves on the machine; a double click off the notes puts
			// a trig with that note on an empty step, and one on a note takes it away.
			board.click(cell(track, empty));
			board.click(rowPoint(track, 8.0f));
			board.settle(4);
			require(model.trackView(track).open && model.notesHeight(track) > 0, "an open MM track shows no notes");
			int s0 = -1;
			for(int s = 0; s < model.steps() && s0 < 0; ++s)
				if(model.note(track, s) >= 0)
					s0 = s;
			require(s0 >= 0, "no note on the track");
			const auto n0 = model.note(track, s0);
			const auto noteOf = [&](const int _step)
			{
				return static_cast<int>(machine.readPattern(pattern).notes[static_cast<size_t>(track)][static_cast<size_t>(_step)]);
			};
			const auto from = board.centre(model.noteRect(track, s0));
			board.drag(from, {from.x, from.y - 2.0f * SequencerModel::g_semitone * ratio});
			board.settle(4);
			require(noteOf(s0) == n0 + 2 && model.note(track, s0) == n0 + 2,
				"note drag set the note to " + std::to_string(noteOf(s0)) + ", not " + std::to_string(n0 + 2));
			const auto target = n0 - 1;
			board.doubleClick(board.point(model.stepX(empty) + model.stepWidth() / 2,
				model.noteY(track, target) + SequencerModel::g_semitone / 2));
			board.settle(4);
			require(trig(machine.readPattern(pattern), track, empty) && noteOf(empty) == target,
				"a double click in the notes lane did not add the note");
			snapshot("_notes");
			board.doubleClick(board.centre(model.noteRect(track, empty)));
			board.settle(4);
			require(!trig(machine.readPattern(pattern), track, empty), "a double click on a note did not take it away");
			std::cout << "  note " << SequencerModel::noteName(n0) << " dragged to "
				<< SequencerModel::noteName(n0 + 2) << ", added and removed on step " << empty + 1 << '\n';
			board.click(rowPoint(track, 8.0f));
			board.settle(2);
		}

		// The ruler's row, for every track: a page toggle there shows its page on all, and again hides it; its arrow
		// opens every track, and again closes them.
		const auto rulerY = SequencerModel::g_topBar + SequencerModel::g_ruler / 2;
		board.click(board.centre(model.pageToggleRect(-1, 1)));
		board.settle(2);
		require(model.showsPage(-1, 1) && model.allOpen(), "the ruler's page toggle did not show the page on every track");
		snapshot("_all");
		board.click(board.centre(model.pageToggleRect(-1, 1)));
		board.settle(2);
		require(!model.showsPageSomewhere(1), "the ruler's page toggle did not hide the page again");
		if(model.allOpen())
		{
			board.click(board.point(8.0f, rulerY));
			board.settle(2);
		}
		board.click(board.point(8.0f, rulerY));
		board.settle(2);
		require(model.allOpen(), "the ruler's arrow did not open every track");
		board.click(board.point(8.0f, rulerY));
		board.settle(2);
		require(!model.trackView(0).open && !model.trackView(model.tracks() - 1).open,
			"the ruler's arrow did not close every track");
		std::cout << "  the ruler's toggles and arrow act on every track\n";

		// Patterns. The pattern button opens all 128; a click on one shows it and the board stops following the
		// machine's. Edits and the length go to the pattern shown, while the machine plays its own undisturbed; the
		// launch triangle makes the machine play the pattern shown, at its own pattern's end.
		const auto playState = [&] { return SequencerViewTestAccess::bridge(*editor)->latestPlay(); };
		require(model.shownPattern() == pattern && model.following(), "the board does not follow the machine");
		board.click(board.centre(model.patternButton()));
		board.settle(2);
		require(model.patternsOpen(), "the pattern button did not open the patterns");
		const auto shown = (pattern + 9) % SequencerModel::g_patterns;
		const auto shownCell = model.patternCell(shown);
		board.move(board.point(shownCell.x + 3.0f, shownCell.y + shownCell.h / 2));
		board.settle(1);
		snapshot("_patterns");
		board.click(board.point(shownCell.x + SequencerModel::g_patternLaunch + 6.0f, shownCell.y + shownCell.h / 2));
		board.settle(4);
		require(!model.patternsOpen() && model.shownPattern() == shown && !model.following()
			&& model.view().pattern == shown,
			"a click in the patterns did not show " + SequencerModel::patternName(shown));
		require(playState().pattern == pattern, "showing a pattern changed the machine's");
		const auto machineBefore = machine.readPattern(pattern);

		// A trig on the pattern shown, and its length eight steps longer, or shorter from 64.
		int freeTrack = -1, freeStep = -1;
		for(int t = 0; t < model.tracks() && freeStep < 0; ++t)
			for(int s = 0; s < model.steps() && freeStep < 0; ++s)
				if(!model.trig(t, s))
				{
					freeTrack = t;
					freeStep = s;
				}
		require(freeStep >= 0, "no free step on " + SequencerModel::patternName(shown));
		board.doubleClick(cell(freeTrack, freeStep));
		board.settle(4);
		require(trig(machine.readPattern(shown), freeTrack, freeStep) && model.trig(freeTrack, freeStep),
			"no trig on the pattern shown");
		const auto shownLength = model.steps();
		const auto newLength = shownLength > 56 ? shownLength - 8 : shownLength + 8;
		const auto lengthAt = board.centre(model.lengthBox());
		board.drag(lengthAt, {lengthAt.x, lengthAt.y - static_cast<float>(newLength - shownLength)
			* SequencerModel::g_lengthDrag * ratio});
		board.settle(4);
		require(machine.readPattern(shown).length == newLength && model.steps() == newLength, "the length box set "
			+ std::to_string(machine.readPattern(shown).length) + " steps, not " + std::to_string(newLength));
		const auto machineAfter = machine.readPattern(pattern);
		require(machineAfter.trigs == machineBefore.trigs && machineAfter.length == machineBefore.length
			&& machineAfter.rowCount == machineBefore.rowCount,
			"an edit to the pattern shown reached the machine's");
		std::cout << "  " << SequencerModel::patternName(shown) << " shown: a trig on track " << freeTrack + 1
			<< " step " << freeStep + 1 << ", length " << shownLength << " -> " << newLength << '\n';

		// Playing: the machine plays its pattern while the board shows the other, with no playhead on it; an edit
		// lands there all the same.
		board.down(board.centre(model.playButton()));
		board.settle(3);
		board.up();
		board.settle(30);
		require(model.playing() && model.playStep() < 0 && playState().pattern == pattern
			&& model.shownPattern() == shown, "playing, the board left the pattern shown or put a playhead on it");
		const auto followAt = model.followButton();
		require(!followAt.empty(), "no way back to the machine's pattern");
		board.doubleClick(cell(freeTrack, freeStep));
		board.settle(4);
		require(!trig(machine.readPattern(shown), freeTrack, freeStep) && playState().pattern == pattern,
			"an edit while playing did not land, or moved the machine");

		// The launch triangle cues it; the machine takes it at its pattern's end, and the board follows again.
		board.click(board.centre(model.launchButton()));
		board.settle(2);
		require(model.cued() == shown, "the launch triangle did not cue the pattern");
		snapshot("_cued");
		int lastStep = -1;
		for(int waited = 0; playState().pattern != shown; ++waited)
		{
			require(waited < 1500, "the machine did not take the launched pattern");
			lastStep = playState().step;
			board.settle(1);
		}
		board.settle(4);
		require(model.following() && model.cued() < 0 && model.playStep() >= 0 && model.followButton().empty(),
			"the board does not follow the launched pattern");
		std::cout << "  launched " << SequencerModel::patternName(shown) << " while "
			<< SequencerModel::patternName(pattern) << " played; it started after step " << lastStep + 1 << '\n';
		snapshot("_launched");

		// Showing the first pattern again, then back to the machine's with the button that offers it.
		board.click(board.centre(model.patternButton()));
		board.settle(2);
		board.click(board.centre(model.patternCell(pattern)));
		board.settle(4);
		require(model.shownPattern() == pattern && !model.following(), "the first pattern not shown again");
		board.click(board.centre(model.followButton()));
		board.settle(4);
		require(model.shownPattern() == shown && model.following() && model.view().pattern == shown,
			"the button did not go back to the machine's pattern");
		board.down(board.centre(model.playButton()));
		board.settle(3);
		board.up();
		board.settle(60);
		require(!model.playing(), "the play button did not stop");

		// Stopped, the machine takes a launched pattern at once: from the patterns, the first one back.
		board.click(board.centre(model.patternButton()));
		board.settle(2);
		const auto firstCell = model.patternCell(pattern);
		board.click(board.point(firstCell.x + 3.0f, firstCell.y + firstCell.h / 2));
		board.settle(10);
		require(playState().pattern == pattern && model.patternsOpen(), "a launch in the patterns did not choose "
			+ SequencerModel::patternName(pattern));
		board.click(board.point(firstCell.x + SequencerModel::g_patternLaunch + 6.0f, firstCell.y + firstCell.h / 2));
		board.settle(4);
		require(model.following() && model.view().pattern == pattern && model.cued() < 0,
			"not back on the first pattern");
		std::cout << "  " << SequencerModel::patternName(pattern) << " launched again while stopped, and followed\n";

		// The play button plays and stops; the playhead follows.
		require(model.playStep() < 0, "playhead shown while stopped");
		board.down(board.centre(model.playButton()));
		board.settle(3);
		board.up();
		board.settle(30);
		const auto playing = model.playStep();
		board.settle(20);
		require(playing >= 0 && model.playStep() >= 0 && model.playStep() != playing,
			"play button: playhead does not follow the sequencer");
		std::cout << "  playhead moved from step " << playing + 1 << " to " << model.playStep() + 1 << '\n';

		board.down(board.centre(model.playButton()));
		board.settle(3);
		board.up();
		board.settle(60);
		require(model.playStep() < 0, "play button did not stop the sequencer");

		// The top bar: a click takes the next speed; a drag up or down sets swing, accent and the tempo.
		{
			const auto dragBy = [&](const SequencerModel::Rect& _r, const float _up)
			{
				board.drag(board.centre(_r), board.point(_r.x + _r.w / 2, _r.y + _r.h / 2 - _up));
				board.settle(4);
			};
			const auto start = machine.readPattern(pattern);
			board.click(board.centre(model.speedBox()));
			board.settle(2);
			require(machine.readPattern(pattern).tempoMultiplier == (start.tempoMultiplier + 1) % model.speeds()
				&& model.speed() == (start.tempoMultiplier + 1) % model.speeds(), "a click did not take the next speed");
			for(int k = 1; k < model.speeds(); ++k)
			{
				board.click(board.centre(model.speedBox()));
				board.settle(2);
			}
			require(machine.readPattern(pattern).tempoMultiplier == start.tempoMultiplier, "the speeds did not come round");

			const auto swingBy = start.swing <= 75 ? 5 : -5;
			dragBy(model.swingBox(), static_cast<float>(swingBy) * SequencerModel::g_lengthDrag);
			require(machine.readPattern(pattern).swing == start.swing + swingBy && model.swing() == start.swing + swingBy,
				"the drag did not set swing");
			dragBy(model.swingBox(), static_cast<float>(-swingBy) * SequencerModel::g_lengthDrag);
			require(machine.readPattern(pattern).swing == start.swing, "swing did not go back");

			if(!mm)
			{
				const auto level = model.accent();
				const auto accentBy = level <= 12 ? 3 : -3;
				dragBy(model.accentBox(), static_cast<float>(accentBy) * SequencerModel::g_lengthDrag);
				require(machine.readPattern(pattern).accentAmount == md::RamBridge::mdAccentValue(level + accentBy)
					&& model.accent() == level + accentBy, "the drag did not set accent");
				dragBy(model.accentBox(), static_cast<float>(-accentBy) * SequencerModel::g_lengthDrag);
				require(model.accent() == level, "accent did not go back");
			}

			require(start.tempo > 0 && model.tempo() == start.tempo, "no tempo read");
			dragBy(model.tempoBox(), 2 * SequencerModel::g_lengthDrag);
			const auto faster = machine.readPattern(pattern).tempo;
			require(std::abs(faster - (start.tempo + 48)) <= 1 && model.tempo() == faster,
				"the drag did not set the tempo two bpm up");
			dragBy(model.tempoBox(), -2 * SequencerModel::g_lengthDrag);
			require(std::abs(machine.readPattern(pattern).tempo - start.tempo) <= 1, "the tempo did not go back");
			std::cout << "  speed came round, swing " << int(start.swing) << "% and back, tempo " << start.tempo / 24.0 << " to "
				<< faster / 24.0 << " bpm and back\n";
		}

		// The machines: the arrow after a track's name opens them; one chosen goes on the track, and back.
		{
			const auto t = 0;
			const auto own = model.machineId(t);
			board.click(board.centre(model.machineArrow(t)));
			board.settle(1);
			require(model.machinesTrack() == t, "the arrow did not open the machines");
			const auto cells = model.machineCells();
			const auto at = std::find_if(cells.begin(), cells.end(), [&](const SequencerModel::MachineCell& _c)
			{
				return _c.id == own;
			});
			require(at != cells.end(), "the track's machine is not among the machines");
			const auto other = std::find_if(cells.begin(), cells.end(), [&](const SequencerModel::MachineCell& _c)
			{
				return _c.family == at->family && _c.id != own;
			});
			require(other != cells.end(), "no other machine in the family");
			snapshot("_machines");
			const auto chosen = *other;
			board.click(board.centre(chosen.rect));
			const auto waitFor = [&](const int _id)
			{
				for(int k = 0; k < 40 && machine.readPattern(pattern).kit.machines[static_cast<size_t>(t)] != _id; ++k)
					board.settle(2);
				board.settle(2);
				return machine.readPattern(pattern).kit.machines[static_cast<size_t>(t)] == _id;
			};
			require(model.machinesTrack() < 0 && waitFor(chosen.id), "the machine was not put on the track");
			require(model.trackName(t) == chosen.family + '-' + chosen.name, "the track's name did not follow its machine");
			board.click(board.centre(model.machineArrow(t)));
			board.settle(1);
			const auto back = model.machineCells();
			board.click(board.centre(std::find_if(back.begin(), back.end(), [&](const SequencerModel::MachineCell& _c)
			{
				return _c.id == own;
			})->rect));
			require(waitFor(own), "the track's machine did not come back");
			std::cout << "  track 1: " << chosen.family << '-' << chosen.name << " (" << chosen.label
				<< ") put on and taken off again\n";
		}

		// The panel button goes back to the panel.
		board.click(board.centre(model.panelButton()));
		context.Update();
		require(!editor->isSequencerViewOpen(), "panel button did not close the board");
		require(body->GetBox().GetSize(Rml::BoxArea::Content) == panelSize, "closing the board resized the body");
		// The panel's button comes back to the board.
		board.settle(2);
		auto& back = SequencerViewTestAccess::openButton(board.view());
		require(back.IsVisible(), "the panel has no button to the board");
		board.click(back.GetAbsoluteOffset(Rml::BoxArea::Border) + back.GetBox().GetSize(Rml::BoxArea::Border) / 2.0f);
		context.Update();
		require(editor->isSequencerViewOpen() && !back.IsVisible(), "the panel's button did not open the board");
		board.click(board.centre(model.panelButton()));
		context.Update();
		require(!editor->isSequencerViewOpen() && back.IsVisible(), "panel button did not close the board again");
		std::cout << "  panel and board buttons switch between them\n";
		std::cout << _name << ": PASS\n";
	}
}

int main()
{
#if defined(MD_SEQUENCER_TEST_MM)
	constexpr auto model = md::MachineModel::Monomachine;
	constexpr auto env = "GEARMULATOR_MM_FIRMWARE_BIN";
	constexpr auto name = "Monomachine";
	constexpr auto test = "mmSequencerViewFirmwareTest";
#else
	constexpr auto model = md::MachineModel::Machinedrum;
	constexpr auto env = "GEARMULATOR_MD_FIRMWARE_BIN";
	constexpr auto name = "Machinedrum";
	constexpr auto test = "mdSequencerViewFirmwareTest";
#endif
	const auto* path = std::getenv(env);
	if(!path || !*path)
	{
		std::cout << test << ": SKIP (" << env << " not set)\n";
		return 77;
	}
	juce::ScopedJuceInitialiser_GUI gui;
	try
	{
		synthLib::RomLoader::addSearchPath(juce::File(path).getParentDirectory().getFullPathName().toStdString());
		std::cout << name << ":\n";
		run(model, name);
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::cerr << test << ": " << _e.what() << '\n';
		return 1;
	}
}
