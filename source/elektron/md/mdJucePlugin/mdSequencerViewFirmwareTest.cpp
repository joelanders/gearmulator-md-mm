// The pattern board in the real editor on the real firmware: open it, then click, double-click and drag in it through
// RmlUi, and check what lands in the emulated machine's RAM. Built once per product, as each links its own skin:
// mdSequencerViewFirmwareTest reads GEARMULATOR_MD_FIRMWARE_BIN, mmSequencerViewFirmwareTest
// GEARMULATOR_MM_FIRMWARE_BIN. With GEARMULATOR_SEQUENCER_SNAPSHOT_DIR set, the board is also painted to
// <dir>/board_<md|mm>.png.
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
		static const SequencerModel& model(const SequencerView& _view) { return _view.m_model; }
		static Rml::Element& board(SequencerView& _view) { return *_view.m_board; }
		static int hoverStep(const SequencerView& _view) { return _view.m_hoverStep; }
		static juceRmlUi::ElemCanvas& canvas(SequencerView& _view) { return *_view.m_canvas; }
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

		md::RamPatternView readPattern(const int _pattern)
		{
			return withDevice([&](md::Device& _device)
			{
				md::RamPatternView view;
				md::MicrocontrollerRamBridgeMemory memory(_device.getHardware().getUC());
				_device.getRamBridge()->readPattern(memory, _pattern, view);
				return view;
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

		// Two clicks at one place within half a second are a double click to RmlUi, so a test that clicks twice in
		// one place means it, and clicks elsewhere in between otherwise.
		void click(const Rml::Vector2f _p, const int _modifiers = 0)
		{
			down(_p, _modifiers);
			up(_modifiers);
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
		const auto cell = [&](const int _step) { return board.centre(model.cell(track, _step)); };
		board.doubleClick(cell(run));
		board.settle();
		require(trig(machine.readPattern(pattern), track, run) && model.trig(track, run), "double click added no trig");
		board.doubleClick(cell(run));
		board.settle();
		require(!trig(machine.readPattern(pattern), track, run) && !model.trig(track, run),
			"second double click did not remove it");
		for(int s = run; s <= run + 3; ++s)
		{
			board.doubleClick(cell(s));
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

		// A drag along the track sweeps all four into the selection.
		board.drag(cell(run), cell(run + 3));
		board.settle(2);
		require(model.selectedTrack() == track && model.selection() == std::vector<int>{run, run + 1, run + 2, run + 3},
			"sweep did not select the four trigs");

		// Dragging the module's volume moves all four by the same amount; a lane for it appears.
		const auto volume = mm ? 13 : 17;
		const auto base = model.base(track, volume);
		require(base >= 0 && !model.number(volume).empty(), "module shows no volume");
		const auto dir = base > 100 ? -1 : 1;
		const auto locks = [&](const int _step)
		{
			const auto* row = findRow(machine.readPattern(pattern), track, volume);
			return row ? static_cast<int>(row->values[static_cast<size_t>(_step)]) : 0xff;
		};
		const auto from = board.centre(model.number(volume));
		board.drag(from, {from.x, from.y - 20.0f * static_cast<float>(dir) * ratio});
		board.settle();
		const auto vb = base + 10 * dir;
		for(int s = run; s <= run + 3; ++s)
			require(std::abs(locks(s) - vb) <= 1, "number drag: step " + std::to_string(s + 1) + " locked to "
				+ std::to_string(locks(s)) + ", not " + std::to_string(vb));
		const auto& lanes = model.lanes();
		const auto laneIt = std::find(lanes.begin(), lanes.end(), static_cast<uint8_t>(volume));
		require(laneIt != lanes.end(), "no lane for the new locks");
		const auto lane = static_cast<int>(laneIt - lanes.begin());
		std::cout << "  module drag locked four trigs to " << locks(run) << " (kit " << base << ")\n";

		// In the lane, a drag on one picked trig sets it alone.
		const auto laneX = [&](const int _step) { return model.stepX(_step) + model.stepWidth() / 2; };
		board.click(cell(run + 1));
		board.settle(2);
		require(model.selection() == std::vector<int>{run + 1}, "click did not pick one trig");
		board.drag(board.point(laneX(run + 1), model.laneValueY(lane, locks(run + 1))),
			board.point(laneX(run + 1), model.laneValueY(lane, 30)));
		board.settle();
		const auto inner = (model.laneHeight() - 8.0f) * ratio;
		const auto tolerance = static_cast<int>(std::ceil(SequencerModel::g_maxValue / inner)) + 1;
		const auto v1 = locks(run + 1);
		require(std::abs(v1 - 30) <= tolerance, "lane drag locked " + std::to_string(v1) + ", not 30");
		require(locks(run) == locks(run + 2) && locks(run + 2) == locks(run + 3) && locks(run) == locks(run + 3)
			&& std::abs(locks(run) - vb) <= 1, "lane drag moved other trigs");
		std::cout << "  lane drag locked one trig to " << v1 << '\n';

		// Shift-click picks from there to the last; the module then moves all three, keeping their spread.
		board.click(cell(run + 3), Rml::Input::KeyModifier::KM_SHIFT);
		board.settle(2);
		require(model.selection() == std::vector<int>{run + 1, run + 2, run + 3}, "shift-click range");
		const auto before = locks(run + 2);
		board.drag(from, {from.x, from.y + 10.0f * ratio});
		board.settle();
		require(std::abs(locks(run + 1) - (v1 - 5)) <= 1 && std::abs(locks(run + 2) - (before - 5)) <= 1
			&& locks(run + 3) == locks(run + 2) && std::abs(locks(run) - vb) <= 1, "module drag on a range");

		if(const auto* dir = std::getenv("GEARMULATOR_SEQUENCER_SNAPSHOT_DIR"); dir && *dir)
		{
			// Three trigs picked and locked, so the snapshot shows a lane and the module's locked values, and the pointer
			// over one segment, which shows its value.
			board.move(board.point(laneX(run + 2), model.laneValueY(lane, locks(run + 2))));
			board.settle(1);
			require(SequencerViewTestAccess::hoverStep(board.view()) == run + 2, "no hover on the lane segment");
			auto& canvas = SequencerViewTestAccess::canvas(board.view());
			const auto size = canvas.GetBox().GetSize(Rml::BoxArea::Content);
			juce::Image image(juce::Image::ARGB, static_cast<int>(size.x * 2), static_cast<int>(size.y * 2), true);
			{
				juce::Graphics g(image);
				g.addTransform(juce::AffineTransform::scale(2.0f));
				SequencerViewTestAccess::paintInto(board.view(), image, g);
			}
			const auto file = juce::File(dir).getChildFile("board_" + std::string(mm ? "mm" : "md") + ".png");
			file.deleteFile();
			juce::FileOutputStream out(file);
			require(out.openedOk() && juce::PNGImageFormat().writeImageToStream(image, out), "snapshot not written");
			std::cout << "  snapshot " << file.getFullPathName() << '\n';
		}

		// A double click in the lane on a picked trig clears the lock on all of them; on the module, on the picked.
		board.doubleClick(board.point(laneX(run + 2), model.laneValueY(lane, locks(run + 2))));
		board.settle();
		require(locks(run + 1) == 0xff && locks(run + 2) == 0xff && locks(run + 3) == 0xff && locks(run) != 0xff,
			"lane double click did not clear the picked trigs' locks");
		board.click(cell(run));
		board.settle(2);
		require(model.selection() == std::vector<int>{run}, "click did not pick the first trig");
		board.doubleClick(board.centre(model.number(volume)));
		board.settle();
		require(locks(run) == 0xff, "module double click did not clear the lock");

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

		// The panel button goes back to the panel.
		board.click(board.centre(model.panelButton()));
		context.Update();
		require(!editor->isSequencerViewOpen(), "panel button did not close the board");
		require(body->GetBox().GetSize(Rml::BoxArea::Content) == panelSize, "closing the board resized the body");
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
