#include "mdComputerKeyboard.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>

using namespace mdJucePlugin::computerKeyboard;

namespace
{
	void require(const bool _ok, const char* _message)
	{
		if(!_ok)
			throw std::runtime_error(_message);
	}

	const Target g_trig1 = Target::button(md::PanelControl::Trigger1);
	const Target g_trig2 = Target::button(md::PanelControl::Trigger2);
	const Target g_function = Target::button(md::PanelControl::Function);
	const Target g_pushA = Target::push(md::PanelEncoder::DataEntryA);

	void testMatching()
	{
		Map map(md::MachineModel::Machinedrum, {});
		require(!map.find('Q', -1) && !map.find('Q', 12), "an empty map bound a key");

		// A Mac binding: the native code decides wherever the press has one.
		map.bind(g_trig1, { '1', 18, "1" });
		require(map.find('1', 18) == g_trig1, "native key did not match");
		require(map.find('!', 18) == g_trig1, "Shift changed the character and lost the native match");
		require(!map.find('1', 19), "a different native key matched by character");
		require(map.find('1', -1) == g_trig1, "a press without a native code did not fall back to the key code");

		// Elsewhere only key codes exist; letters match in either case.
		map.bind(g_trig2, { 'Q', -1, "Q" });
		require(map.find('q', -1) == g_trig2 && map.find('Q', -1) == g_trig2, "letter case mattered");
		require(!map.find('W', -1), "an unbound key matched");
	}

	void testBindMovesKey()
	{
		Map map(md::MachineModel::Machinedrum, {});
		map.bind(g_trig1, { 'A', -1, "A" });
		map.bind(g_pushA, { 'A', -1, "A" });
		require(!map.getTable()[g_trig1].valid(), "a key stayed on its old control");
		require(map.find('A', -1) == g_pushA, "the key did not move");
		map.clear(g_pushA);
		require(!map.find('A', -1), "clear left the key bound");

		// Controls the machine lacks are not bound.
		require(!isAvailable(md::MachineModel::Machinedrum, Target::button(md::PanelControl::Track1)),
			"test assumption: the Machinedrum has no track buttons");
		map.bind(Target::button(md::PanelControl::Track1), { 'T', -1, "T" });
		require(!map.find('T', -1), "bound a control the machine does not have");
	}

	void testText()
	{
		Table table;
		table[g_trig1] = { '1', 18, "1" };
		table[g_function] = { 0x10000f, -1, "Tab key" };
		table[g_pushA] = { 63236, 122, "F1" };

		Table read;
		require(fromText(toText(table), md::MachineModel::Machinedrum, read), "own text was not a key map");
		require(read == table, "text round trip changed the table");

		// From another operating system: key codes stay, native codes go.
		const std::string other = std::string("gearmulator-keys 1\nplatform ")
			+ (std::string(platformName()) == "mac" ? "windows" : "mac") + "\nbutton Trigger1 49 18 1\n";
		require(fromText(other, md::MachineModel::Machinedrum, read), "foreign map rejected");
		require(read[g_trig1] == Key{ '1', -1, "1" }, "foreign native code kept or key code lost");

		// A pasted map with a note above it, junk lines, unknown names, a control the machine lacks and a
		// key bound twice: what can be used is used, the rest is listed.
		const std::string pasted =
			"# my map\n"
			"\n"
			"gearmulator-keys 1\n"
			"button Trigger1 81 -1 Q\n"
			"button Trigger2 81 -1 Q\n"
			"button Nonsense 87 -1 W\n"
			"button Track1 69 -1 E\n"
			"knob DataEntryA 82 -1 R\n"
			"push DataEntryA x -1 T\n"
			"push DataEntryB 89\n"
			"push DataEntryC 90 -1 key with spaces  \n";
		std::vector<std::string> skipped;
		require(fromText(pasted, md::MachineModel::Machinedrum, read, &skipped), "pasted map rejected");
		require(!read[g_trig1].valid() && read[g_trig2] == Key{ 'Q', -1, "Q" }, "the later binding did not win");
		require(read[Target::push(md::PanelEncoder::DataEntryC)].label == "key with spaces", "label lost or untrimmed");
		require(skipped.size() == 6, "wrong number of skipped-line notes");
		require(skipped[0].rfind("line 5:", 0) == 0, "notes do not give line numbers");

		require(!fromText("hello\nbutton Trigger1 81 -1 Q\n", md::MachineModel::Machinedrum, read),
			"text without the header was taken as a map");
	}

	void testLearn()
	{
		Map map(md::MachineModel::Machinedrum, {});
		require(!map.learn({ 'Q', -1, "Q" }), "learned without a target");

		map.beginLearn(g_function);
		require(map.isLearning() && map.getLearnTarget() == g_function, "learn did not start");
		require(map.learn({ 0x10000f, -1, "Tab key" }), "learn refused a key");
		require(!map.isLearning() && map.find(0x10000f, -1) == g_function, "learn did not bind and stop");

		map.beginLearnSequence({ g_trig1, Target::button(md::PanelControl::Track1), g_trig2, g_pushA });
		require(map.getSequenceSize() == 3, "the sequence kept a control the machine does not have");
		require(map.learn({ '1', -1, "1" }), "first key of the run refused");
		// The auto-repeat of the key just learned must not bind the next control.
		require(!map.learn({ '1', -1, "1" }) && map.getLearnTarget() == g_trig2, "a repeat advanced the run");
		require(map.learn({ '2', -1, "2" }) && map.learn({ '3', -1, "3" }), "run refused a new key");
		require(!map.isLearning(), "the run did not end after the last control");
		require(map.find('1', -1) == g_trig1 && map.find('2', -1) == g_trig2 && map.find('3', -1) == g_pushA,
			"run bound the wrong controls");

		map.beginLearn(g_trig1);
		map.cancelLearn();
		require(!map.isLearning() && map.find('1', -1) == g_trig1, "cancel changed a binding");
	}

	void testFile()
	{
		const char* const tmp = std::getenv("TMPDIR");
		const std::string path = std::string(tmp ? tmp : "/tmp") + "/mdComputerKeyboardTest_keys.txt";
		std::remove(path.c_str());
		{
			Map map(md::MachineModel::Monomachine, path);
			require(!map.find('1', -1), "a missing file bound keys");
			map.bind(g_trig1, { '1', 18, "1" });
		}
		{
			Map map(md::MachineModel::Monomachine, path);
			require(map.getTable()[g_trig1] == Key{ '1', 18, "1" }, "the binding was not saved and loaded");
			map.clearAll();
		}
		{
			Map map(md::MachineModel::Monomachine, path);
			require(!map.find('1', 18), "clear all was not saved");
		}
		std::remove(path.c_str());
	}
}

int main()
{
	try
	{
		testMatching();
		testBindMovesKey();
		testText();
		testLearn();
		testFile();
		std::puts("Computer keyboard map: matching, text, learn and file passed.");
		return 0;
	}
	catch(const std::exception& _e)
	{
		std::fprintf(stderr, "%s\n", _e.what());
		return 1;
	}
}
