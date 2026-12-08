#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "dsp56kBase/ringbuffer.h"
#include "dsp56kEmu/audio.h"
#include "synthLib/audioTypes.h"

namespace md
{
	template<size_t Channels, size_t Capacity>
	class HostAudioQueue
	{
	public:
		using Frame = std::array<dsp56k::TWord, Channels>;

		template<typename Fill>
		bool emplace(const Fill& _fill)
		{
			const bool dropped = m_frames.full();
			if(dropped)
				m_frames.pop_front();
			m_frames.emplace_back(_fill);
			return dropped;
		}

		bool push(const Frame& _frame)
		{
			return emplace([&_frame](Frame& _destination) { _destination = _frame; });
		}

		bool pop(Frame& _frame)
		{
			if(m_frames.empty())
				return false;
			_frame = m_frames.pop_front();
			return true;
		}

		size_t drop(const size_t _count)
		{
			const auto dropped = std::min(_count, m_frames.size());
			for(size_t i = 0; i < dropped; ++i)
				m_frames.pop_front();
			return dropped;
		}

		void clear()
		{
			drop(m_frames.size());
		}

		size_t trimTo(const size_t _maximum)
		{
			const size_t dropped = m_frames.size() > _maximum
				? m_frames.size() - _maximum : 0;
			for(size_t i = 0; i < dropped; ++i)
				m_frames.pop_front();
			return dropped;
		}

		bool empty() const { return m_frames.empty(); }
		size_t size() const { return m_frames.size(); }
		static constexpr size_t capacity() { return Capacity; }

	private:
		dsp56k::RingBuffer<Frame, Capacity, false, false> m_frames;
	};

	using RealtimeHostAudioQueue = HostAudioQueue<6, dsp56k::Audio::RingBufferSize>;
	using RealtimeHostAudioInputQueue = HostAudioQueue<2, dsp56k::Audio::RingBufferSize * 2>;

	inline void mapCodecOutputFrame(RealtimeHostAudioQueue::Frame& _hostFrame,
		const dsp56k::Audio::TxFrame& _codecFrame)
	{
		_hostFrame.fill(0);
		const auto slots = std::min<size_t>(_codecFrame.size(), 2);
		for(size_t slot = 0; slot < slots; ++slot)
		{
			for(size_t transmitter = 0; transmitter < 3; ++transmitter)
				_hostFrame[transmitter * 2 + slot]
					= _codecFrame[slot][transmitter];
		}
	}

	template<size_t Capacity>
	size_t appendHostAudioInput(HostAudioQueue<2, Capacity>& _queue,
		const synthLib::TAudioInputs& _inputs, const uint32_t _sourceFrames,
		const uint32_t _sourceOffset, const uint32_t _frames)
	{
		size_t dropped = 0;
		for(uint32_t i = 0; i < _frames; ++i)
		{
			typename HostAudioQueue<2, Capacity>::Frame frame{};
			const auto sourceIndex = _sourceOffset + i;
			for(size_t channel = 0; channel < frame.size(); ++channel)
			{
				if(_inputs[channel] && sourceIndex < _sourceFrames)
					frame[channel] = dsp56k::sample2dsp(_inputs[channel][sourceIndex]);
			}
			if(_queue.push(frame))
				++dropped;
		}
		return dropped;
	}

	// ADC samples belong to machine time even while a receiver is stopped. A
	// plain FIFO preserves the boot interval as a permanent, unreported delay.
	template<size_t Capacity>
	class HostAudioInputTimeline
	{
	public:
		using Frame = typename HostAudioQueue<2, Capacity>::Frame;
		void reset(const int64_t _firstFrame)
		{
			m_queue.clear();
			m_frontFrame = m_startFrame = _firstFrame;
		}
		size_t append(const synthLib::TAudioInputs& _inputs, const uint32_t _sourceFrames,
			const uint32_t _sourceOffset, const uint32_t _frames, const int64_t _firstFrame)
		{
			if(m_frontFrame + static_cast<int64_t>(m_queue.size()) != _firstFrame)
				reset(_firstFrame); // machine time advanced without host input
			const auto dropped = appendHostAudioInput(m_queue, _inputs, _sourceFrames, _sourceOffset, _frames);
			m_frontFrame += static_cast<int64_t>(dropped);
			return dropped;
		}
		bool readAt(const int64_t _frame, Frame& _result)
		{
			if(_frame < m_frontFrame)
				return false;
			const auto skip = static_cast<size_t>(std::min<uint64_t>(
				static_cast<uint64_t>(_frame - m_frontFrame), m_queue.size()));
			m_frontFrame += static_cast<int64_t>(m_queue.drop(skip));
			if(m_frontFrame != _frame || !m_queue.pop(_result))
				return false;
			++m_frontFrame;
			return true;
		}
		bool beforeStart(const int64_t _frame) const { return _frame < m_startFrame; }
		size_t size() const { return m_queue.size(); }
	private:
		HostAudioQueue<2, Capacity> m_queue;
		int64_t m_frontFrame = 0, m_startFrame = 0;
	};
	using RealtimeHostAudioInputTimeline = HostAudioInputTimeline<RealtimeHostAudioInputQueue::capacity()>;

	// DSP1's codec frames do not reach the host one per frame of machine time. A host block gets up to 7
	// frames more than it asked for and the next ones as many less, or first less and then more: up to 5
	// less, a whole small block without a frame (measured after each host block of 1 to 2,048 frames, both
	// machines, block link on and off). A queue that keeps one host block of frames, as it did, turns each
	// of these into a silent frame and a frame thrown away once the host block is smaller than the swing.
	// So the queue keeps frames in hand:
	// - The first g_hostAudioOutputCushionFrames frames of the codec stream are held back. Frames that are
	//   up to that many late are still in time for their host block. This delays the output for good, by
	//   181 microseconds, which Device reports to the host as latency. 8 is the 5 that were seen missing
	//   plus 3, and no less than the whole swing of either machine's default path (7), so that a stream
	//   which happens to start at the top of a swing has enough below it.
	// - Up to g_hostAudioOutputSpareFrames frames stay queued after a host block however small it is, and
	//   one host block's worth after a larger one, as before. The 16 above the cushion are for frames that
	//   come early, more than twice the 7 that were seen. They cost queue space and no delay.
	// - When a frame is later than that, the output stays silent until the cushion is in the queue again.
	//   No codec frame is dropped for it, so frames that all come at once leave more than the cushion in
	//   hand.
	// - A late frame is made up for with the next host block. When the queue holds less than the cushion
	//   after every chunk of g_hostAudioOutputQuietFrames frames of silence, it is short for good. The
	//   stream then waits for its cushion as well: nobody hears a few frames more of silence.
	// The last two put the cushion back after the Monomachine's boot. For half a second, nine seconds in,
	// DSP1's frames come about 174 at a time when the host blocks are smaller than about 180 frames, and
	// without these two rules that left three frames or fewer in the queue at some block sizes.
	inline constexpr uint32_t g_hostAudioOutputCushionFrames = 8;
	inline constexpr uint32_t g_hostAudioOutputSpareFrames = 24;
	inline constexpr uint32_t g_hostAudioOutputQuietFrames = 4096;

	// The codec stream as the host hears it. Whoever owns the queue keeps it with the queue.
	struct HostAudioOutputStream
	{
		enum class State : uint8_t
		{
			Stopped,	// waits for its cushion, and the silence is nobody's loss: no codec frame yet, the
						// machine ran without the host, or the queue was short while there was nothing to hear
			Refilling,	// a frame was too late: silent, and counted as missing, until the cushion is back
			Playing
		};
		State state = State::Stopped;
		uint32_t quietFrames = 0;	// host frames of silence in a row, up to now, with a short queue after each chunk
	};

	// What one renderHostAudio call did to the codec stream.
	struct HostAudioRenderResult
	{
		size_t missing = 0;	// output frames left silent because the codec had not delivered them in time
		size_t trimmed = 0;	// queued frames thrown away after the block to bound what is carried
	};

	// Drain a scheduler-owned codec queue into six host channels while advancing
	// the machine by the full requested duration. Existing carry is always older
	// than newly generated audio and is therefore copied first. Splitting oversized
	// offline blocks keeps fixed storage bounded without changing machine time.
	// The stream plays once the cushion is in the queue: what the machine produced beyond it is played at
	// the end of that chunk, where the newest frame belongs in time.
	template<size_t Capacity, typename Advance>
	HostAudioRenderResult renderHostAudio(HostAudioQueue<6, Capacity>& _queue,
		std::array<std::vector<dsp56k::TWord>, 6>& _outputs,
		const uint32_t _frames, HostAudioOutputStream& _stream, Advance&& _advance)
	{
		static_assert(Capacity > g_hostAudioOutputSpareFrames, "the queue cannot hold the spare frames");
		static_assert(g_hostAudioOutputSpareFrames >= g_hostAudioOutputCushionFrames, "the cushion would be trimmed");
		using State = HostAudioOutputStream::State;

		typename HostAudioQueue<6, Capacity>::Frame frame{};
		HostAudioRenderResult result;
		uint32_t outputOffset = 0;
		while(outputOffset < _frames)
		{
			// The spare frames can be in the queue while the machine adds a chunk to it
			const auto chunk = std::min<uint32_t>(_frames - outputOffset,
				static_cast<uint32_t>(Capacity - g_hostAudioOutputSpareFrames));
			uint32_t chunkOutput = 0;
			const auto copyAvailable = [&]
			{
				while(chunkOutput < chunk && _queue.pop(frame))
				{
					for(uint32_t channel = 0; channel < frame.size(); ++channel)
						_outputs[channel][outputOffset + chunkOutput] = frame[channel];
					++chunkOutput;
				}
			};
			const auto silent = [&]
			{
				for(const auto& output : _outputs)
				{
					for(uint32_t i = 0; i < chunk; ++i)
					{
						if(output[outputOffset + i])
							return false;
					}
				}
				return true;
			};
			if(_stream.state == State::Playing)
				copyAvailable();
			_advance(chunk);
			if(_stream.state == State::Playing)
			{
				copyAvailable();
				if(chunkOutput < chunk)
				{
					result.missing += chunk - chunkOutput;
					_stream = {State::Refilling};
				}
				else if(_queue.size() >= g_hostAudioOutputCushionFrames || !silent())
				{
					_stream.quietFrames = 0;
				}
				else if((_stream.quietFrames += chunk) >= g_hostAudioOutputQuietFrames)
				{
					_stream = {};
				}
			}
			else if(_queue.size() >= g_hostAudioOutputCushionFrames)
			{
				const auto play = _queue.size() - g_hostAudioOutputCushionFrames;
				chunkOutput = play < chunk ? chunk - static_cast<uint32_t>(play) : 0;
				if(_stream.state == State::Refilling)
					result.missing += chunkOutput;
				_stream = {State::Playing};
				copyAvailable();
			}
			else if(_stream.state == State::Refilling)
			{
				result.missing += chunk;
			}
			outputOffset += chunk;
		}

		// A host block's worth of surplus is kept as before. Below that the spare frames are the limit: a
		// limit of one host block would throw the cushion away at every small block.
		result.trimmed = _queue.trimTo(std::min<size_t>(
			std::max<size_t>(_frames, g_hostAudioOutputSpareFrames), Capacity));
		return result;
	}
}
