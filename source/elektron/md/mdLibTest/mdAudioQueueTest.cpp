#include "mdLib/mdhostaudioqueue.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
	void require(const bool _condition, const char* const _message)
	{
		if(!_condition)
			throw std::runtime_error(_message);
	}

	void verifyHostAudioInputLookAhead()
	{
		md::HostAudioQueue<2, 16> queue;
		const md::HostAudioQueue<2, 16>::Frame silence{};
		for(uint32_t i = 0; i < 3; ++i)
			queue.push(silence);

		const std::array<float, 8> left{
			0.01f, 0.02f, 0.03f, 0.04f, 0.05f, 0.06f, 0.07f, 0.08f};
		const std::array<float, 8> right{
			-0.01f, -0.02f, -0.03f, -0.04f, -0.05f, -0.06f, -0.07f, -0.08f};
		const synthLib::TAudioInputs inputs{
			left.data(), right.data(), nullptr, nullptr};
		require(md::appendHostAudioInput(queue, inputs, left.size(), 0, 4) == 0,
			"host input unexpectedly overflowed");

		md::HostAudioQueue<2, 16>::Frame frame{};
		for(uint32_t i = 0; i < 3; ++i)
			require(queue.pop(frame) && frame[0] == 0 && frame[1] == 0,
				"host input look-ahead did not begin with silence");
		for(uint32_t sample = 0; sample < 2; ++sample)
			require(queue.pop(frame)
				&& frame[0] == dsp56k::sample2dsp(left[sample])
				&& frame[1] == dsp56k::sample2dsp(right[sample]),
				"host input changed during simulated scheduler overshoot");

		require(md::appendHostAudioInput(queue, inputs, left.size(), 4, 4) == 0,
			"host input continuation unexpectedly overflowed");
		for(uint32_t sample = 2; sample < left.size(); ++sample)
			require(queue.pop(frame)
				&& frame[0] == dsp56k::sample2dsp(left[sample])
				&& frame[1] == dsp56k::sample2dsp(right[sample]),
				"host input continuity was lost across callback blocks");
		require(queue.empty(), "host input queue retained unexpected samples");

		md::HostAudioQueue<2, 4> bounded;
		require(md::appendHostAudioInput(bounded, inputs, left.size(), 0, 6) == 2,
			"host input overflow telemetry did not count dropped frames");
	}

	void verifyHostAudioInputTimeline()
	{
		md::HostAudioInputTimeline<16> timeline;
		std::array<float,16> samples{};
		for(unsigned i=0;i<samples.size();++i) samples[i]=(i+1)/32.0f;
		synthLib::TAudioInputs inputs{}; inputs[0]=samples.data();
		md::HostAudioInputTimeline<16>::Frame frame{};
		constexpr int64_t origin=44100ll*86400*2;
		timeline.reset(origin);
		require(timeline.append(inputs,16,0,12,origin)==0, "timeline append overflowed");
		require(timeline.beforeStart(origin-1) && !timeline.readAt(origin-1,frame),
			"pre-start silence consumed a real input frame");
		// A receiver starting late reads the current ADC sample, not the first
		// buffered sample from firmware boot. Future frames remain available.
		require(timeline.readAt(origin+9,frame) && frame[0]==dsp56k::sample2dsp(samples[9]),
			"ADC startup retained a stale FIFO backlog");
		require(timeline.size()==2 && timeline.readAt(origin+10,frame)
			&& frame[0]==dsp56k::sample2dsp(samples[10]), "ADC timeline lost continuity");
		require(timeline.append(inputs,16,12,4,origin+12)==0, "contiguous append failed");
		require(timeline.readAt(origin+15,frame) && frame[0]==dsp56k::sample2dsp(samples[15]),
			"ADC position drifted across append boundaries");
		require(!timeline.readAt(origin+16,frame), "ADC invented unavailable future input");
		require(timeline.append(inputs,16,0,4,origin+100)==0
			&& timeline.beforeStart(origin+99), "discontinuous host time retained old audio");
		require(timeline.readAt(origin+100,frame) && frame[0]==dsp56k::sample2dsp(samples[0]),
			"ADC did not resume at the new input origin");
	}

	void verifyHostAudioOutputRouting()
	{
		dsp56k::Audio::TxFrame codecFrame;
		codecFrame.resize(2);
		codecFrame[0] = {10, 20, 30};
		codecFrame[1] = {11, 21, 31};
		md::RealtimeHostAudioQueue::Frame mappedFrame{};
		md::mapCodecOutputFrame(mappedFrame, codecFrame);
		require(mappedFrame == md::RealtimeHostAudioQueue::Frame{
			10, 11, 20, 21, 30, 31},
			"codec slots and transmitters were mapped to the wrong host channels");

		codecFrame.resize(1);
		md::mapCodecOutputFrame(mappedFrame, codecFrame);
		require(mappedFrame == md::RealtimeHostAudioQueue::Frame{
			10, 0, 20, 0, 30, 0},
			"missing codec slot did not map to silent host channels");
	}

	// A codec that emits the frames 1, 2, 3 ... and what the host gets to hear of them
	struct HostOutput
	{
		static constexpr size_t Capacity = 64;
		static constexpr uint32_t Cushion = md::g_hostAudioOutputCushionFrames;
		static constexpr uint32_t Spare = md::g_hostAudioOutputSpareFrames;

		md::HostAudioQueue<6, Capacity> queue;
		std::array<std::vector<dsp56k::TWord>, 6> outputs;
		std::vector<dsp56k::TWord> played;	// the first channel of every host frame so far, 0 is silence
		std::vector<uint32_t> chunks;		// what the machine was asked to advance by
		bool silence = false;				// the codec emits silent frames instead
		md::HostAudioOutputStream stream;
		dsp56k::TWord next = 1;
		size_t missing = 0, trimmed = 0;

		// One host block. _produced(chunk) is the number of frames the codec emits while the machine advances by chunk.
		template<typename Produced>
		void render(const uint32_t _frames, const Produced& _produced)
		{
			for(auto& output : outputs)
				output.assign(_frames, 0);	// as Hardware::processAudio does
			const auto result = md::renderHostAudio(queue, outputs, _frames, stream, [&](const uint32_t _chunk)
			{
				chunks.push_back(_chunk);
				for(uint32_t i = 0, count = _produced(_chunk); i < count; ++i)
				{
					if(silence)
					{
						queue.push({});
						continue;
					}
					const auto value = next++;
					queue.emplace([value](md::HostAudioQueue<6, Capacity>::Frame& _frame)
					{
						for(size_t channel = 0; channel < _frame.size(); ++channel)
							_frame[channel] = value + static_cast<dsp56k::TWord>(channel * 100000);
					});
				}
			});
			missing += result.missing;
			trimmed += result.trimmed;
			for(uint32_t i = 0; i < _frames; ++i)
			{
				for(size_t channel = 1; channel < outputs.size(); ++channel)
					require(outputs[channel][i] == (outputs[0][i]
						? outputs[0][i] + static_cast<dsp56k::TWord>(channel * 100000) : 0),
						"host output channels of one frame do not belong together");
				played.push_back(outputs[0][i]);
			}
		}
		// One host block, at the end of which the codec owes _owed frames (negative: it is ahead by that many)
		void render(const uint32_t _frames, const int _owed = 0)
		{
			render(_frames, [&](const uint32_t _chunk)
			{
				const int count = static_cast<int>(_chunk) + m_owed - _owed;
				require(count >= 0, "the test asks the codec to take frames back");
				m_owed = _owed;
				return static_cast<uint32_t>(count);
			});
		}
		// Host blocks until the codec owes _owed frames. It falls behind by a host block per block at most.
		void renderUntil(const uint32_t _frames, const int _owed)
		{
			while(m_owed + static_cast<int>(_frames) < _owed)
				render(_frames, m_owed + static_cast<int>(_frames));
			render(_frames, _owed);
		}
		bool playing() const { return stream.state == md::HostAudioOutputStream::State::Playing; }
		bool stopped() const { return stream.state == md::HostAudioOutputStream::State::Stopped; }
		// The codec frames played so far are 1, 2, 3 ... with none left out, whatever silence is between them
		bool nothingDropped() const
		{
			dsp56k::TWord expected = 1;
			for(const auto frame : played)
			{
				if(frame && frame != expected++)
					return false;
			}
			return expected > 1;
		}
		size_t silentFrames() const { return static_cast<size_t>(std::count(played.begin(), played.end(), 0u)); }
		// Everything played so far is _silence silent frames and then 1, 2, 3 ... without a gap
		bool gapless(const size_t _silence) const
		{
			for(size_t i = 0; i < played.size(); ++i)
			{
				if(played[i] != (i < _silence ? 0 : static_cast<dsp56k::TWord>(i - _silence + 1)))
					return false;
			}
			return played.size() > _silence;
		}

	private:
		int m_owed = 0;
	};

	void verifyHostAudioOutputStart()
	{
		const auto cushion = HostOutput::Cushion;
		{
			// The machine boots: no codec frame yet, which is silence and not a lost frame
			HostOutput host;
			host.render(16, [](uint32_t) { return 0u; });
			host.render(16, [](uint32_t) { return 0u; });
			require(!host.playing() && host.missing == 0 && host.trimmed == 0,
				"silence before the codec runs was counted as missing frames");
			// The codec starts and has emitted the cushion and three frames when the host block ends. Its first
			// frame was due that many frames before the end, and is played one cushion later: three before the end.
			host.render(16, [&](uint32_t) { return cushion + 3; });
			require(host.playing() && host.queue.size() == cushion && host.missing == 0,
				"the codec stream did not start with its cushion in the queue");
			for(int i = 0; i < 3; ++i)
				host.render(16);
			require(host.gapless(3 * 16 - 3) && host.queue.size() == cushion && host.missing == 0 && host.trimmed == 0,
				"the codec stream is not played one cushion late and without a gap");
		}
		for(const uint32_t block : {1u, 2u, 3u, 5u})
		{
			// Host blocks smaller than the cushion: it takes several of them to fill
			HostOutput host;
			for(uint32_t frames = 0; frames < 64; frames += block)
				host.render(block);
			require(host.playing() && host.gapless(cushion) && host.queue.size() == cushion
				&& host.missing == 0 && host.trimmed == 0,
				"small host blocks did not start the stream one cushion late");
		}
	}

	void verifyHostAudioOutputCushion()
	{
		const auto cushion = static_cast<int>(HostOutput::Cushion);
		const auto headroom = static_cast<int>(HostOutput::Spare) - cushion;
		for(const uint32_t block : {1u, 2u, 3u, 4u, 8u, 16u})
		{
			HostOutput host;
			for(int i = 0; i < 16; ++i)
				host.render(block);
			// The codec falls behind by up to the cushion, in steps of every size, and catches up in one go ...
			for(int late = 1; late <= cushion; ++late)
			{
				for(int step = 1; step <= late; ++step)
				{
					for(int owed = step; owed < late; owed += step)
						host.renderUntil(block, owed);
					host.renderUntil(block, late);
					host.render(block);
					host.render(block);
				}
			}
			require(host.missing == 0 && host.trimmed == 0, "a codec frame that was late within the cushion was lost");
			// ... and it runs ahead by up to the headroom
			for(int early = 1; early <= headroom; ++early)
			{
				host.render(block, -early);
				require(host.queue.size() == static_cast<size_t>(cushion + early), "early codec frames were not kept");
				host.renderUntil(block, 0);
			}
			// From as far ahead as it gets to as far behind as it gets, and back
			host.render(block, -headroom);
			host.renderUntil(block, cushion);
			require(host.queue.empty(), "the test did not use the whole cushion");
			host.render(block, -headroom);
			host.renderUntil(block, 0);
			require(host.missing == 0 && host.trimmed == 0 && host.gapless(HostOutput::Cushion),
				"codec frames within the cushion and its headroom were lost");
		}
	}

	void verifyHostAudioOutputRefill()
	{
		const auto cushion = HostOutput::Cushion;
		const auto nothing = [](uint32_t) { return 0u; };
		{
			// The codec stops for longer than the cushion lasts and then goes on as if nothing had happened.
			// Every silent frame counts as missing, also the ones it takes to get the cushion back.
			HostOutput host;
			for(int i = 0; i < 16; ++i)
				host.render(1);
			for(uint32_t i = 0; i < cushion + 40; ++i)
				host.render(1, nothing);
			require(!host.playing() && host.missing == 40 && host.queue.empty(), "a stalled stream was not counted");
			for(uint32_t i = 0; i < cushion; ++i)
				host.render(1);
			require(host.playing() && host.missing == 40 + cushion && host.queue.size() == cushion,
				"a stream that came back did not wait for its cushion");
			for(int i = 0; i < 16; ++i)
				host.render(1);
			require(host.nothingDropped() && host.silentFrames() == cushion + host.missing && host.trimmed == 0
				&& host.queue.size() == cushion, "a stream that came back lost codec frames or its cushion");
		}
		{
			// The late frames come all at once: there is no more silence than it took to wait for them, and
			// they leave more than the cushion in hand
			HostOutput host;
			for(int i = 0; i < 16; ++i)
				host.render(1);
			host.renderUntil(1, static_cast<int>(cushion + 10));
			require(!host.playing() && host.missing == 10, "frames later than the cushion were not counted as missing");
			host.render(1);
			require(host.playing() && host.missing == 10 && host.queue.size() == cushion + 10,
				"late frames that came at once were not all kept");
			for(int i = 0; i < 16; ++i)
				host.render(1);
			require(host.nothingDropped() && host.silentFrames() == cushion + 10 && host.trimmed == 0,
				"late frames that came at once were not played without a gap");
		}
		{
			// A larger host block, and the codec three frames further behind than the cushion covers: the last
			// three frames of the block are silent. It makes up those three in the next block, which starts
			// with the silence that refills the cushion, and the rest after that: two cushions in hand then.
			HostOutput host;
			host.render(16);
			host.render(16, static_cast<int>(cushion + 3));
			require(!host.playing() && host.missing == 3, "the late end of a host block was not counted as missing");
			host.render(16, static_cast<int>(cushion));
			require(host.playing() && host.missing == 3 + cushion - 3 && host.queue.size() == cushion,
				"a host block after a late one did not start with the silence that refills the cushion");
			host.render(16, 0);
			host.render(16);
			require(host.nothingDropped() && host.silentFrames() == cushion + host.missing && host.trimmed == 0
				&& host.queue.size() == 2 * cushion, "frames were lost around a late host block");
		}
	}

	void verifyHostAudioOutputQuietRefill()
	{
		const auto cushion = static_cast<int>(HostOutput::Cushion);
		const auto quiet = md::g_hostAudioOutputQuietFrames;
		for(const uint32_t block : {1u, 4u, 16u, 32u})
		{
			// The codec falls behind by five frames and stays there: three frames in hand. While the machine
			// is silent that is taken for a late frame, for a time ...
			HostOutput host;
			host.silence = true;
			for(int i = 0; i < 16; ++i)
				host.render(block);
			host.renderUntil(block, 5);
			while(host.stream.quietFrames + block < quiet)
				host.render(block, 5);
			require(host.playing() && host.queue.size() == 3 && host.stream.quietFrames + 2 * block > quiet,
				"a short queue was not given the time to recover");
			// ... and then the stream waits until the cushion is back
			host.render(block, 5);
			require(host.stopped() && host.queue.size() == 3 && host.missing == 0,
				"a silent stream with a short queue did not wait for its cushion");
			// What the machine plays after that comes out whole, with the cushion behind it
			host.silence = false;
			for(int i = 0; i < 16; ++i)
				host.render(block, 5);
			require(host.playing() && host.queue.size() >= HostOutput::Cushion && host.nothingDropped()
				&& host.missing == 0 && host.trimmed == 0,
				"the cushion did not come back while the machine was silent");
		}
		{
			// A queue that is short now and then is in use, not short for good
			HostOutput host;
			host.silence = true;
			for(int i = 0; i < 16; ++i)
				host.render(1);
			for(uint32_t frames = 0; frames < 4 * quiet; frames += 100)
			{
				host.renderUntil(1, 5);
				for(int i = 0; i < 93; ++i)
					host.render(1, 5);
				host.render(1);
				host.render(1);
			}
			require(host.playing() && host.queue.size() == HostOutput::Cushion && host.missing == 0,
				"late frames that were made up for stopped a silent stream");
		}
		{
			// With sound it plays on: frames that can be heard are not held back
			HostOutput host;
			for(int i = 0; i < 16; ++i)
				host.render(1);
			host.renderUntil(1, cushion);
			for(uint32_t frames = 0; frames < 2 * quiet; ++frames)
				host.render(1, cushion);
			require(host.playing() && host.queue.empty() && host.gapless(HostOutput::Cushion) && host.missing == 0,
				"a stream with a short queue held frames back that could be heard");
		}
	}

	void verifyHostAudioOutputLimits()
	{
		const auto cushion = static_cast<int>(HostOutput::Cushion);
		const auto headroom = static_cast<int>(HostOutput::Spare) - cushion;
		{
			// One frame later than the cushion covers: one silent host frame, counted, and no codec frame lost
			HostOutput host;
			for(int i = 0; i < 16; ++i)
				host.render(1);
			for(int owed = 1; owed <= cushion + 1; ++owed)
				host.render(1, owed);
			require(host.missing == 1 && host.trimmed == 0,
				"a frame later than the cushion was not counted as missing");
			for(int i = 0; i < 16; ++i)
				host.render(1);
			std::vector<dsp56k::TWord> heard;
			for(const auto frame : host.played)
			{
				if(frame)
					heard.push_back(frame);
			}
			require(heard.size() + HostOutput::Cushion + 1 == host.played.size(),
				"more than one host frame stayed silent");
			for(size_t i = 0; i < heard.size(); ++i)
				require(heard[i] == i + 1, "a late codec frame was dropped instead of played late");
			// The silent frame has delayed the stream by one more frame: the same lateness now fits
			for(int owed = 1; owed <= cushion + 1; ++owed)
				host.render(1, owed);
			host.render(1);
			require(host.missing == 1 && host.trimmed == 0, "the cushion did not grow by the frame that was missing");
		}
		{
			// Two frames earlier than the headroom covers: the two oldest are thrown away, counted
			HostOutput host;
			for(int i = 0; i < 16; ++i)
				host.render(1);
			host.render(1, -(headroom + 2));
			require(host.trimmed == 2 && host.missing == 0 && host.queue.size() == HostOutput::Spare,
				"frames beyond the spare frames were not thrown away and counted");
		}
		{
			// A larger host block keeps a block of surplus, as it did before there was a cushion ...
			static_assert(HostOutput::Spare < 32, "this test needs a host block larger than the spare frames");
			const auto surplus = 32 - cushion;
			HostOutput host;
			host.render(32);
			host.render(32, -surplus);
			require(host.trimmed == 0 && host.queue.size() == 32, "a host block of surplus was not kept");
			// ... and a small block that follows it trims to the spare frames
			host.render(1, -surplus);
			require(host.trimmed == 32 - HostOutput::Spare && host.queue.size() == HostOutput::Spare,
				"stale surplus survived a small host block");
		}
		{
			// A block of no frames leaves the queue alone
			HostOutput host;
			host.render(16);
			host.render(0);
			host.render(16);
			require(host.gapless(HostOutput::Cushion) && host.missing == 0 && host.trimmed == 0,
				"an empty host block disturbed the stream");
		}
		{
			// A host block larger than the queue is rendered in chunks that leave room for the spare frames
			HostOutput host;
			host.render(16);
			host.chunks.clear();
			host.render(300, -headroom);
			uint32_t sum = 0;
			for(const auto chunk : host.chunks)
			{
				require(chunk + HostOutput::Spare <= HostOutput::Capacity,
					"a chunk leaves no room for the spare frames");
				sum += chunk;
			}
			require(sum == 300 && host.chunks.size() > 1,
				"an oversized host block did not advance the machine by its length");
			require(host.gapless(HostOutput::Cushion) && host.missing == 0 && host.trimmed == 0,
				"an oversized host block lost codec frames");
		}
	}
}

int main()
{
	try
	{
		verifyHostAudioInputLookAhead();
		verifyHostAudioInputTimeline();
		verifyHostAudioOutputRouting();
		verifyHostAudioOutputStart();
		verifyHostAudioOutputCushion();
		verifyHostAudioOutputRefill();
		verifyHostAudioOutputQuietRefill();
		verifyHostAudioOutputLimits();
		std::cout << "mdAudioQueueTest: PASS\n";
		return 0;
	}
	catch(const std::exception& _error)
	{
		std::cerr << "mdAudioQueueTest: " << _error.what() << '\n';
		return 1;
	}
}
