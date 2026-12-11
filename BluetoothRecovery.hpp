#pragma once

namespace BluetoothRecovery
{
	using winrt::Windows::Devices::Enumeration::DeviceInformation;
	using winrt::Windows::Devices::Enumeration::DeviceInformationCollection;
	using namespace winrt::Windows::Devices::Radios;
	using winrt::Windows::Foundation::IAsyncAction;
	using winrt::Windows::Foundation::IAsyncOperation;
	using winrt::Windows::Media::Audio::AudioPlaybackConnection;
	using namespace std::chrono_literals;

	inline IAsyncOperation<Radio> FindActiveRadio()
	{
		if (co_await Radio::RequestAccessAsync() != RadioAccessStatus::Allowed)
			throw winrt::hresult_error(E_ACCESSDENIED, L"Windows denied access to the Bluetooth switch.");

		Radio active{ nullptr };
		for (auto const& radio : co_await Radio::GetRadiosAsync())
		{
			if (radio.Kind() == RadioKind::Bluetooth && radio.State() == RadioState::On)
			{
				if (active)
					throw winrt::hresult_error(E_FAIL, L"Multiple Bluetooth radios are on. Use Windows Bluetooth Settings to manage them.");
				active = radio;
			}
		}
		if (!active)
			throw winrt::hresult_error(E_FAIL, L"No active Bluetooth radio was found. Check Windows Bluetooth Settings.");
		co_return active;
	}

	inline IAsyncOperation<bool> SetRadioState(Radio radio, RadioState desired)
	{
		try
		{
			if (co_await radio.SetStateAsync(desired) == RadioAccessStatus::Allowed)
			{
				auto deadline = std::chrono::steady_clock::now() + 8s;
				while (radio.State() != desired)
				{
					if (std::chrono::steady_clock::now() >= deadline)
						co_return false;
					co_await winrt::resume_after(200ms);
				}
				co_return true;
			}
		}
		CATCH_LOG();
		co_return false;
	}

	inline IAsyncAction RestartRadio(Radio radio)
	{
		// Once Off has been requested, also request On when Windows times out reporting Off.
		const bool wasOff = co_await SetRadioState(radio, RadioState::Off);
		try
		{
			if (wasOff)
				co_await winrt::resume_after(2s);
		}
		CATCH_LOG();
		bool isOn = co_await SetRadioState(radio, RadioState::On);
		if (!isOn)
			isOn = co_await SetRadioState(radio, RadioState::On);
		if (!isOn)
			throw winrt::hresult_error(E_FAIL, L"Could not confirm Bluetooth is back on. Open Windows Bluetooth Settings and turn it on.");
		if (!wasOff)
			throw winrt::hresult_error(E_FAIL, L"Bluetooth is on, but Windows did not confirm that it switched off.");
	}

	inline IAsyncOperation<DeviceInformationCollection> WaitForSources(std::vector<std::wstring> targets)
	{
		auto selector = AudioPlaybackConnection::GetDeviceSelector();
		auto deadline = std::chrono::steady_clock::now() + 12s;
		for (;;)
		{
			try
			{
				auto sources = co_await DeviceInformation::FindAllAsync(selector);
				auto remaining = targets;
				for (auto const& source : sources)
					std::erase(remaining, std::wstring(source.Id()));
				if (remaining.empty() || std::chrono::steady_clock::now() >= deadline)
				{
					// A paired source can reappear just before the playback service is ready.
					if (remaining.size() != targets.size())
						co_await winrt::resume_after(1s);
					co_return sources;
				}
			}
			catch (winrt::hresult_error const&)
			{
				if (std::chrono::steady_clock::now() >= deadline)
					throw;
			}
			co_await winrt::resume_after(500ms);
		}
	}
}
