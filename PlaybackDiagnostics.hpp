#pragma once

// Called off the window thread. Each sample reads the endpoint meter only.
void AppendOutputSample(std::wstring& report)
{
	auto enumerator = winrt::create_instance<IMMDeviceEnumerator>(__uuidof(MMDeviceEnumerator));
	winrt::com_ptr<IMMDevice> output;
	winrt::check_hresult(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, output.put()));

	winrt::com_ptr<IPropertyStore> properties;
	winrt::check_hresult(output->OpenPropertyStore(STGM_READ, properties.put()));
	PROPVARIANT name{};
	auto clearName = wil::scope_exit([&] { PropVariantClear(&name); });
	winrt::check_hresult(properties->GetValue(PKEY_Device_FriendlyName, &name));
	if (name.vt == VT_LPWSTR && name.pwszVal)
		report += std::wstring(L"\r\nMultimedia output: ") + name.pwszVal;

	winrt::com_ptr<IAudioEndpointVolume> volume;
	winrt::check_hresult(output->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, volume.put_void()));
	BOOL muted;
	float level;
	winrt::check_hresult(volume->GetMute(&muted));
	winrt::check_hresult(volume->GetMasterVolumeLevelScalar(&level));
	report += L"\r\nVolume: " + std::to_wstring(static_cast<int>(level * 100 + 0.5f)) + L"%";
	report += muted ? L" (muted)" : L" (unmuted)";

	winrt::com_ptr<IAudioMeterInformation> meter;
	winrt::check_hresult(output->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, meter.put_void()));
	float peak = 0;
	for (int i = 0; i < 20; ++i)
	{
		Sleep(100);
		float sample;
		winrt::check_hresult(meter->GetPeakValue(&sample));
		peak = (std::max)(sample, peak);
	}
	report += L"\r\nPeak on this output (2 s, all apps): " + std::to_wstring(peak * 100) + L"%";
}

winrt::fire_and_forget ShowPlaybackStatus()
{
	static bool sampling = false;
	if (sampling)
		co_return;
	sampling = true;
	winrt::apartment_context ui;
	std::wstring report = L"Playback sessions: " + std::to_wstring(g_audioPlaybackConnections.size());
	report += g_autoRepair ? L"\r\nAuto-repair: on" : L"\r\nAuto-repair: off";
	for (const auto& [id, session] : g_audioPlaybackConnections)
	{
		try
		{
			report += L"\r\n" + std::wstring(session->device.Name()) + L" - ";
			if (session->phase == PlaybackPhase::Opening)
				report += L"Opening";
			else if (session->phase == PlaybackPhase::WaitingForDevice)
				report += L"Open request accepted, waiting for device";
			else
				report += session->connection.State() == AudioPlaybackConnectionState::Opened ? L"Open" : L"Closed";
			if (session->repair && session->repair->last() != AudioRepair::Result::None)
				report += std::wstring(L"\r\nLast audio check: ") + AudioRepair::describe(session->repair->last());
		}
		catch (winrt::hresult_error const& error)
		{
			report += error.message();
		}
	}

	try
	{
		co_await winrt::resume_background();
		winrt::init_apartment();
		auto uninitialize = wil::scope_exit([] { winrt::uninit_apartment(); });
		AppendOutputSample(report);
	}
	catch (winrt::hresult_error const& error)
	{
		report += L"\r\nOutput measurement unavailable: ";
		report += error.message();
	}
	try
	{
		co_await ui;
		if (!g_shuttingDown)
			MessageBoxW(g_hWnd, report.c_str(), _(L"Audio status"), MB_OK);
		sampling = false;
	}
	CATCH_LOG();
}
