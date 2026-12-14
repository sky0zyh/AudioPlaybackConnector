#pragma once

#include <audioclient.h>
#include <audiopolicy.h>
#include <devicetopology.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace AudioRepair
{
	using namespace std::chrono_literals;

	// Ignore the tiny non-zero mixer noise observed even on a stalled stream.
	constexpr float noiseFloor = 0.0000001f;

	struct Episode
	{
		bool handled = false;
		unsigned idleSamples = 0;

		bool shouldCheck(bool streaming, bool signal)
		{
			if (!streaming)
			{
				if (++idleSamples >= 2)
					handled = false;
				return false;
			}
			idleSamples = 0;
			if (signal)
				handled = true;
			return !handled;
		}
	};

	inline bool equal(std::wstring_view a, std::wstring_view b)
	{
		return a.size() == b.size() && !a.empty() &&
			CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
	}

	template<class T>
	winrt::com_ptr<T> activate(IMMDevice* device)
	{
		winrt::com_ptr<T> result;
		winrt::check_hresult(device->Activate(__uuidof(T), CLSCTX_ALL, nullptr, result.put_void()));
		return result;
	}

	inline std::wstring friendlyName(IMMDevice* device)
	{
		winrt::com_ptr<IPropertyStore> properties;
		winrt::check_hresult(device->OpenPropertyStore(STGM_READ, properties.put()));
		PROPVARIANT name{};
		auto clear = wil::scope_exit([&] { PropVariantClear(&name); });
		winrt::check_hresult(properties->GetValue(PKEY_Device_FriendlyName, &name));
		return name.vt == VT_LPWSTR && name.pwszVal ? name.pwszVal : L"";
	}

	struct Source
	{
		winrt::com_ptr<IMMDeviceEnumerator> devices;
		winrt::com_ptr<IMMDevice> input;
		winrt::com_ptr<IAudioMeterInformation> meter;
		winrt::com_ptr<IKsJackDescription> jack;
		std::wstring name, sessionSuffix;

		bool streaming() const
		{
			if (!jack)
				return false;
			KSJACK_DESCRIPTION status{};
			winrt::check_hresult(jack->GetJackDescription(0, &status));
			return status.IsConnected != FALSE;
		}

		bool signal() const
		{
			float peak = 0;
			winrt::check_hresult(meter->GetPeakValue(&peak));
			return peak > noiseFloor;
		}
	};

	// A2DP SNK inputs can be hidden from EnumAudioEndpoints. Walk only the
	// selected AudioPlaybackConnection's adapter and verify the reverse link.
	inline Source findSource(std::wstring const& id)
	{
		if (id.size() < 4 || !equal(std::wstring_view(id).substr(id.size() - 4), L"\\SNK"))
			throw winrt::hresult_error(E_INVALIDARG);
		Source source;
		source.devices = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
		auto adapterId = L"{2}." + id;
		winrt::com_ptr<IMMDevice> adapter;
		winrt::check_hresult(source.devices->GetDevice(adapterId.c_str(), adapter.put()));
		auto topology = activate<IDeviceTopology>(adapter.get());
		UINT count = 0;
		winrt::check_hresult(topology->GetConnectorCount(&count));
		for (UINT i = 0; i != count; ++i)
		{
			winrt::com_ptr<IConnector> connector;
			winrt::check_hresult(topology->GetConnector(i, connector.put()));
			wil::unique_cotaskmem_string endpointId;
			if (FAILED(connector->GetDeviceIdConnectedTo(endpointId.put())) || !endpointId)
				continue;
			winrt::com_ptr<IMMDevice> device;
			winrt::check_hresult(source.devices->GetDevice(endpointId.get(), device.put()));
			DWORD state = 0;
			EDataFlow flow{};
			winrt::check_hresult(device->GetState(&state));
			winrt::check_hresult(device.as<IMMEndpoint>()->GetDataFlow(&flow));
			if (state != DEVICE_STATE_ACTIVE || flow != eCapture)
				continue;
			winrt::com_ptr<IConnector> back;
			winrt::check_hresult(activate<IDeviceTopology>(device.get())->GetConnector(0, back.put()));
			wil::unique_cotaskmem_string owner;
			winrt::check_hresult(back->GetDeviceIdConnectedTo(owner.put()));
			if (source.input || !owner || !equal(owner.get(), adapterId))
				throw winrt::hresult_error(E_UNEXPECTED);
			auto guid = wcsrchr(endpointId.get(), L'{');
			GUID parsed{};
			if (!guid || FAILED(CLSIDFromString(guid, &parsed)))
				throw winrt::hresult_error(E_INVALIDARG);
			source.sessionSuffix = std::wstring(L"%b") + guid;
			source.name = friendlyName(device.get());
			source.input = device;
			source.meter = activate<IAudioMeterInformation>(device.get());
			// Some drivers expose no stream indication. Manual repair remains available.
			connector.as<IPart>()->Activate(CLSCTX_ALL, __uuidof(IKsJackDescription), source.jack.put_void());
		}
		if (!source.input || source.name.empty())
			throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
		return source;
	}

	inline bool matches(std::wstring_view name, std::wstring_view id, Source const& source)
	{
		return equal(name, source.name) && !source.sessionSuffix.empty() && id.size() >= source.sessionSuffix.size() &&
			equal(id.substr(id.size() - source.sessionSuffix.size()), source.sessionSuffix);
	}

	struct Target
	{
		winrt::com_ptr<ISimpleAudioVolume> volume;
		winrt::com_ptr<IAudioEndpointVolume> input, output;
		winrt::com_ptr<IAudioSessionControl2> session;

		bool available() const
		{
			BOOL muted = FALSE;
			float level = 0;
			AudioSessionState state{};
			return session && SUCCEEDED(session->GetState(&state)) && state == AudioSessionStateActive &&
				SUCCEEDED(volume->GetMute(&muted)) && !muted &&
				SUCCEEDED(volume->GetMasterVolume(&level)) && level > 0 &&
				SUCCEEDED(input->GetMute(&muted)) && !muted &&
				SUCCEEDED(input->GetMasterVolumeLevelScalar(&level)) && level > 0 &&
				SUCCEEDED(output->GetMute(&muted)) && !muted &&
				SUCCEEDED(output->GetMasterVolumeLevelScalar(&level)) && level > 0;
		}
	};

	// Match the render session by both the exact capture GUID and its display
	// name. Never change an endpoint volume or guess from a shared process ID.
	inline Target findTarget(Source const& source)
	{
		Target target;
		winrt::com_ptr<IMMDeviceCollection> outputs;
		winrt::check_hresult(source.devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, outputs.put()));
		UINT n = 0;
		winrt::check_hresult(outputs->GetCount(&n));
		for (UINT i = 0; i < n; ++i)
		{
			winrt::com_ptr<IMMDevice> device;
			winrt::check_hresult(outputs->Item(i, device.put()));
			auto manager = activate<IAudioSessionManager2>(device.get());
			winrt::com_ptr<IAudioSessionEnumerator> sessions;
			winrt::check_hresult(manager->GetSessionEnumerator(sessions.put()));
			int count = 0;
			winrt::check_hresult(sessions->GetCount(&count));
			for (int j = 0; j < count; ++j)
			{
				winrt::com_ptr<IAudioSessionControl> control;
				winrt::check_hresult(sessions->GetSession(j, control.put()));
				auto session = control.as<IAudioSessionControl2>();
				AudioSessionState state{};
				wil::unique_cotaskmem_string name, id;
				if (FAILED(session->GetState(&state)) || state != AudioSessionStateActive ||
					session->IsSystemSoundsSession() != S_FALSE ||
					FAILED(session->GetDisplayName(name.put())) || !name ||
					FAILED(session->GetSessionIdentifier(id.put())) || !id || !matches(name.get(), id.get(), source))
					continue;
				if (target.session)
					return {};
				target = { session.as<ISimpleAudioVolume>(), activate<IAudioEndpointVolume>(source.input.get()),
					activate<IAudioEndpointVolume>(device.get()), session };
			}
		}
		return target;
	}

	enum class Result { None, Healthy, Inactive, Unavailable, Muted, Restored, NoSignal, Failed, RestoreFailed };

	inline const wchar_t* describe(Result result)
	{
		switch (result)
		{
		case Result::Healthy: return L"Audio is already arriving. No change made.";
		case Result::Inactive: return L"Playback paused or the connection changed. No change made.";
		case Result::Unavailable: return L"Could not identify a unique Bluetooth mixer session. No change made.";
		case Result::Muted: return L"The session or output is muted, silent or inactive. No change made.";
		case Result::Restored: return L"Refreshed the phone mixer session. Audio signal detected.";
		case Result::NoSignal: return L"Refreshed the phone mixer session. No signal yet. Check playback on the phone.";
		case Result::RestoreFailed: return L"Could not restore the phone session. Check its mute switch in Volume mixer.";
		default: return L"Windows could not complete the audio check.";
		}
	}

	inline Result evaluate(bool streaming, UINT32 frames, UINT64 position, bool signal)
	{
		if (!streaming)
			return Result::Inactive;
		return (frames || position || signal) ? Result::Healthy : Result::None;
	}

	// No sample data is read. A silent packet is still progress. A failure
	// to query the clock is not evidence that a stream has stopped.
	template<class Cancel>
	Result checkFrames(Source const& source, Cancel cancel)
	{
		auto client = activate<IAudioClient>(source.input.get());
		WAVEFORMATEX* format = nullptr;
		winrt::check_hresult(client->GetMixFormat(&format));
		auto release = wil::scope_exit([&] { CoTaskMemFree(format); });
		winrt::check_hresult(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, format, nullptr));
		winrt::com_ptr<IAudioCaptureClient> packets;
		winrt::com_ptr<IAudioClock> clock;
		winrt::check_hresult(client->GetService(__uuidof(IAudioCaptureClient), packets.put_void()));
		winrt::check_hresult(client->GetService(__uuidof(IAudioClock), clock.put_void()));
		winrt::check_hresult(client->Start());
		auto stop = wil::scope_exit([&] { client->Stop(); });
		for (int i = 0; i < 30; ++i)
		{
			Sleep(100);
			if (cancel())
				return Result::Inactive;
			UINT32 frames = 0;
			UINT64 position = 0, timestamp = 0;
			winrt::check_hresult(packets->GetNextPacketSize(&frames));
			if (clock->GetPosition(&position, &timestamp) != S_OK)
				return Result::Failed;
			auto sample = evaluate(source.streaming(), frames, position, source.signal());
			if (sample != Result::None)
				return sample;
		}
		return Result::None;
	}

	template<class Volume, class Wait>
	Result refresh(Volume& volume, Wait wait)
	{
		BOOL muted = TRUE;
		if (FAILED(volume.GetMute(&muted)) || muted)
			return Result::Muted;
		if (FAILED(volume.SetMute(TRUE, nullptr)))
			return Result::Failed;

		// Own only the mute we applied. Stop, disconnect and exit shorten
		// the wait, but never bypass restoration.
		auto restore = wil::scope_exit([&] { volume.SetMute(FALSE, nullptr); });
		wait();
		for (int i = 0; i != 3; ++i)
		{
			if ((SUCCEEDED(volume.GetMute(&muted)) && !muted) ||
				(SUCCEEDED(volume.SetMute(FALSE, nullptr)) && SUCCEEDED(volume.GetMute(&muted)) && !muted))
			{
				restore.release();
				return Result::NoSignal;
			}
			Sleep(30);
		}
		return Result::RestoreFailed;
	}

	// Each session owns one worker. All Core Audio objects stay in its MTA.
	// Destroying the monitor requests stop and joins before CloseSession.
	class Monitor
	{
		std::wstring id;
		HWND window;
		UINT message;
		std::mutex lock;
		std::condition_variable_any wake;
		std::atomic_bool enabled, manual = false;
		std::atomic<Result> result = Result::None;
		std::atomic_bool notify = false;
		std::jthread worker;

		Result check(Source const& source, Episode& episode, bool requested, std::stop_token stop)
		{
			auto cancel = [&] { return stop.stop_requested() || (!requested && !enabled.load()); };
			if (!requested && !episode.shouldCheck(source.streaming(), source.signal()))
				return Result::None;
			if (source.signal())
				return Result::Healthy;
			auto target = findTarget(source);
			if (!target.session)
				return Result::Unavailable;
			if (!target.available())
				return Result::Muted;
			if (!requested)
			{
				auto progress = checkFrames(source, cancel);
				if (progress == Result::Healthy)
					episode.handled = true;
				if (progress != Result::None)
					return progress;
			}
			// The extra shared stream must be gone before we mute the renderer.
			if ((!requested && !findSource(id).streaming()) || cancel())
				return Result::Inactive;
			if (source.signal())
				return Result::Healthy;
			if (!target.available())
				return Result::Muted;
			if (cancel())
				return Result::Inactive;
			episode.handled = true;
			auto outcome = refresh(*target.volume.get(), [&] {
				for (int i = 0; i != 22 && !cancel(); ++i)
					Sleep(50);
			});
			if (outcome == Result::NoSignal)
			{
				for (int i = 0; i != 15 && !cancel(); ++i)
				{
					Sleep(100);
					if (source.signal())
						return Result::Restored;
				}
			}
			return outcome;
		}

		void run(std::stop_token stop) noexcept
		{
			try
			{
				winrt::init_apartment();
				auto uninit = wil::scope_exit([] { winrt::uninit_apartment(); });
				Episode episode;
				while (!stop.stop_requested())
				{
					{
						std::unique_lock guard(lock);
						wake.wait_for(guard, stop, 1s, [&] { return manual.load(); });
					}
					if (stop.stop_requested())
						break;
					bool requested = manual.exchange(false);
					if (!requested && !enabled)
					{
						episode = {};
						continue;
					}
					Result outcome = Result::None;
					try
					{
						// Reacquire the topology so an old jack snapshot cannot keep a paused phone active.
						outcome = check(findSource(id), episode, requested, stop);
					}
					catch (...)
					{
						outcome = Result::Failed;
					}
					if (requested || outcome == Result::Restored || outcome == Result::NoSignal || outcome == Result::RestoreFailed)
					{
						result = outcome;
						if (requested || outcome == Result::RestoreFailed)
						{
							notify = true;
							PostMessageW(window, message, 0, 0);
						}
					}
				}
			}
			CATCH_LOG();
		}

	public:
		Monitor(std::wstring device, HWND owner, UINT report, bool automatic)
			: id(std::move(device)), window(owner), message(report), enabled(automatic),
			  worker([this](std::stop_token stop) { run(stop); }) {}

		void automatic(bool on) { enabled = on; }
		void request()
		{
			std::lock_guard guard(lock);
			manual = true;
			wake.notify_one();
		}
		Result last() const { return result.load(); }
		bool takeNotification() { return notify.exchange(false); }
	};
}
