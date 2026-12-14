#include "pch.h"
#include "AudioPlaybackConnector.h"
#include "PlaybackDiagnostics.hpp"
#include "BluetoothRecovery.hpp"

LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
void SetupFlyout();
void SetupMenu();
bool IsCurrentSession(Session const&);
void CloseSession(Session);
winrt::fire_and_forget ConnectDevice(DeviceInformation);
winrt::fire_and_forget RestoreDevice(std::wstring);
winrt::fire_and_forget RestartBluetoothAndReconnect();
void SetupDevicePicker();
void SetupSvgIcon();
void UpdateNotifyIcon();

int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
	_In_opt_ HINSTANCE hPrevInstance,
	_In_ LPWSTR    lpCmdLine,
	_In_ int       nCmdShow)
{
	UNREFERENCED_PARAMETER(hPrevInstance);
	UNREFERENCED_PARAMETER(lpCmdLine);
	UNREFERENCED_PARAMETER(nCmdShow);

	// Keep one tray host per Windows session, including simultaneous launches.
	wil::unique_handle instanceMutex(CreateMutexExW(nullptr, L"Local\\AudioPlaybackConnector.Instance", 0, SYNCHRONIZE));
	const DWORD mutexError = GetLastError();
	if (!instanceMutex)
	{
		LOG_WIN32(mutexError);
		return EXIT_FAILURE;
	}
	if (mutexError == ERROR_ALREADY_EXISTS)
		return EXIT_SUCCESS;

	g_hInst = hInstance;

	winrt::init_apartment(winrt::apartment_type::single_threaded);

	bool supported = false;
	try
	{
		using namespace winrt::Windows::Foundation::Metadata;

		supported = ApiInformation::IsTypePresent(winrt::name_of<DesktopWindowXamlSource>()) &&
			ApiInformation::IsTypePresent(winrt::name_of<AudioPlaybackConnection>());
	}
	catch (winrt::hresult_error const&)
	{
		supported = false;
		LOG_CAUGHT_EXCEPTION();
	}
	if (!supported)
	{
		TaskDialog(nullptr, nullptr, _(L"Unsupported Operating System"), nullptr, _(L"AudioPlaybackConnector is not supported on this operating system version."), TDCBF_OK_BUTTON, TD_ERROR_ICON, nullptr);
		return EXIT_FAILURE;
	}

	WNDCLASSEXW wcex = {
		.cbSize = sizeof(wcex),
		.lpfnWndProc = WndProc,
		.hInstance = hInstance,
		.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_AUDIOPLAYBACKCONNECTOR)),
		.hCursor = LoadCursorW(nullptr, IDC_ARROW),
		.lpszClassName = L"AudioPlaybackConnector",
		.hIconSm = wcex.hIcon
	};

	RegisterClassExW(&wcex);

	// When parent window size is 0x0 or invisible, the dpi scale of menu is incorrect. Here we set window size to 1x1 and use WS_EX_LAYERED to make window looks like invisible.
	g_hWnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TOPMOST, L"AudioPlaybackConnector", nullptr, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hInstance, nullptr);
	FAIL_FAST_LAST_ERROR_IF_NULL(g_hWnd);
	FAIL_FAST_IF_WIN32_BOOL_FALSE(SetLayeredWindowAttributes(g_hWnd, 0, 0, LWA_ALPHA));

	DesktopWindowXamlSource desktopSource;
	auto desktopSourceNative2 = desktopSource.as<IDesktopWindowXamlSourceNative2>();
	winrt::check_hresult(desktopSourceNative2->AttachToWindow(g_hWnd));
	winrt::check_hresult(desktopSourceNative2->get_WindowHandle(&g_hWndXaml));

	g_xamlCanvas = Canvas();
	desktopSource.Content(g_xamlCanvas);

	LoadSettings();
	SetupFlyout();
	SetupMenu();
	SetupDevicePicker();
	SetupSvgIcon();

	g_nid.hWnd = g_niid.hWnd = g_hWnd;
	wcscpy_s(g_nid.szTip, _(L"AudioPlaybackConnector"));
	UpdateNotifyIcon();

	WM_TASKBAR_CREATED = RegisterWindowMessageW(L"TaskbarCreated");
	LOG_LAST_ERROR_IF(WM_TASKBAR_CREATED == 0);

	PostMessageW(g_hWnd, WM_CONNECTDEVICE, 0, 0);

	MSG msg;
	while (GetMessageW(&msg, nullptr, 0, 0))
	{
		BOOL processed = FALSE;
		winrt::check_hresult(desktopSourceNative2->PreTranslateMessage(&msg, &processed));
		if (!processed)
		{
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
	}

	return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	switch (message)
	{
	case WM_CLOSE:
		if (g_restartingBluetooth)
		{
			g_exitAfterBluetoothRestart = true;
			break;
		}
		return DefWindowProcW(hWnd, message, wParam, lParam);
	case WM_AUDIOREPAIR:
	{
		std::wstring report;
		for (const auto& [id, session] : g_audioPlaybackConnections)
		{
			if (session->repair && session->repair->takeNotification())
				report += std::wstring(session->device.Name()) + L"\r\n" + AudioRepair::describe(session->repair->last()) + L"\r\n";
		}
		if (!report.empty() && !g_shuttingDown)
			MessageBoxW(hWnd, report.c_str(), _(L"Repair silent audio"), MB_OK);
		break;
	}
	case WM_RESTARTBLUETOOTH:
		RestartBluetoothAndReconnect();
		break;
	case WM_DESTROY:
		g_shuttingDown = true;
		if (g_reconnect)
			SaveSettings();
		while (!g_audioPlaybackConnections.empty())
			CloseSession(g_audioPlaybackConnections.begin()->second);
		if (!g_reconnect)
			SaveSettings();
		Shell_NotifyIconW(NIM_DELETE, &g_nid);
		PostQuitMessage(0);
		break;
	case WM_SETTINGCHANGE:
		if (lParam && CompareStringOrdinal(reinterpret_cast<LPCWCH>(lParam), -1, L"ImmersiveColorSet", -1, TRUE) == CSTR_EQUAL)
		{
			UpdateNotifyIcon();
		}
		break;
	case WM_NOTIFYICON:
		switch (LOWORD(lParam))
		{
		case NIN_SELECT:
		case NIN_KEYSELECT:
		{
			if (g_restartingBluetooth)
				break;
			using namespace winrt::Windows::UI::Popups;

			RECT iconRect;
			auto hr = Shell_NotifyIconGetRect(&g_niid, &iconRect);
			if (FAILED(hr))
			{
				LOG_HR(hr);
				break;
			}

			auto dpi = GetDpiForWindow(hWnd);
			Rect rect = {
				static_cast<float>(iconRect.left * USER_DEFAULT_SCREEN_DPI / dpi),
				static_cast<float>(iconRect.top * USER_DEFAULT_SCREEN_DPI / dpi),
				static_cast<float>((iconRect.right - iconRect.left) * USER_DEFAULT_SCREEN_DPI / dpi),
				static_cast<float>((iconRect.bottom - iconRect.top) * USER_DEFAULT_SCREEN_DPI / dpi)
			};

			SetWindowPos(hWnd, HWND_TOPMOST, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), SWP_HIDEWINDOW);
			SetForegroundWindow(hWnd);
			g_devicePicker.Show(rect, Placement::Above);
		}
		break;
		case WM_RBUTTONUP: // Menu activated by mouse click
			g_menuFocusState = FocusState::Pointer;
			break;
		case WM_CONTEXTMENU:
		{
			if (g_menuFocusState == FocusState::Unfocused)
				g_menuFocusState = FocusState::Keyboard;

			auto dpi = GetDpiForWindow(hWnd);
			Point point = {
				static_cast<float>(GET_X_LPARAM(wParam) * USER_DEFAULT_SCREEN_DPI / dpi),
				static_cast<float>(GET_Y_LPARAM(wParam) * USER_DEFAULT_SCREEN_DPI / dpi)
			};

			SetWindowPos(g_hWndXaml, 0, 0, 0, 0, 0, SWP_NOZORDER | SWP_SHOWWINDOW);
			SetWindowPos(g_hWnd, HWND_TOPMOST, 0, 0, 1, 1, SWP_SHOWWINDOW);
			SetForegroundWindow(hWnd);

			g_xamlMenu.ShowAt(g_xamlCanvas, point);
		}
		break;
		}
		break;
	case WM_CONNECTDEVICE:
		if (g_reconnect)
		{
			for (const auto& id : std::vector(g_lastDevices))
				RestoreDevice(id);
		}
		break;
	default:
		if (WM_TASKBAR_CREATED && message == WM_TASKBAR_CREATED)
		{
			UpdateNotifyIcon();
		}
		return DefWindowProcW(hWnd, message, wParam, lParam);
	}
	return 0;
}

void SetupFlyout()
{
	TextBlock textBlock;
	textBlock.Text(_(L"All connections will be closed.\nExit anyway?"));
	textBlock.Margin({ 0, 0, 0, 12 });

	static CheckBox checkbox;
	checkbox.IsChecked(g_reconnect);
	checkbox.Content(winrt::box_value(_(L"Reconnect on next start")));

	Button button;
	button.Content(winrt::box_value(_(L"Exit")));
	button.HorizontalAlignment(HorizontalAlignment::Right);
	button.Click([](const auto&, const auto&) {
		g_reconnect = checkbox.IsChecked().Value();
		PostMessageW(g_hWnd, WM_CLOSE, 0, 0);
	});

	StackPanel stackPanel;
	stackPanel.Children().Append(textBlock);
	stackPanel.Children().Append(checkbox);
	stackPanel.Children().Append(button);

	Flyout flyout;
	flyout.ShouldConstrainToRootBounds(false);
	flyout.Content(stackPanel);

	g_xamlFlyout = flyout;
}

void SetupMenu()
{
	// https://docs.microsoft.com/en-us/windows/uwp/design/style/segoe-ui-symbol-font
	FontIcon settingsIcon;
	settingsIcon.Glyph(L"\xE713");

	MenuFlyoutItem settingsItem;
	settingsItem.Text(_(L"Bluetooth Settings"));
	settingsItem.Icon(settingsIcon);
	settingsItem.Click([](const auto&, const auto&) {
		winrt::Windows::System::Launcher::LaunchUriAsync(Uri(L"ms-settings:bluetooth"));
	});

	FontIcon closeIcon;
	closeIcon.Glyph(L"\xE8BB");

	MenuFlyoutItem exitItem;
	exitItem.Text(_(L"Exit"));
	exitItem.Icon(closeIcon);
	exitItem.Click([](const auto&, const auto&) {
		if (g_audioPlaybackConnections.size() == 0)
		{
			PostMessageW(g_hWnd, WM_CLOSE, 0, 0);
			return;
		}

		RECT iconRect;
		auto hr = Shell_NotifyIconGetRect(&g_niid, &iconRect);
		if (FAILED(hr))
		{
			LOG_HR(hr);
			return;
		}

		auto dpi = GetDpiForWindow(g_hWnd);

		SetWindowPos(g_hWnd, HWND_TOPMOST, iconRect.left, iconRect.top, 0, 0, SWP_HIDEWINDOW);
		g_xamlCanvas.Width(static_cast<float>((iconRect.right - iconRect.left) * USER_DEFAULT_SCREEN_DPI / dpi));
		g_xamlCanvas.Height(static_cast<float>((iconRect.bottom - iconRect.top) * USER_DEFAULT_SCREEN_DPI / dpi));

		g_xamlFlyout.ShowAt(g_xamlCanvas);
	});

	MenuFlyoutSubItem repairItem;
	repairItem.Text(_(L"Repair silent audio"));

	ToggleMenuFlyoutItem autoRepair;
	autoRepair.Text(_(L"Auto-repair silent audio"));
	autoRepair.IsChecked(g_autoRepair);
	autoRepair.Click([](const auto& sender, const auto&) {
		g_autoRepair = sender.template as<ToggleMenuFlyoutItem>().IsChecked();
		for (const auto& [id, session] : g_audioPlaybackConnections)
			if (session->repair)
				session->repair->automatic(g_autoRepair);
	});

	MenuFlyoutSubItem reconnectItem;
	reconnectItem.Text(_(L"Reconnect audio"));

	MenuFlyoutItem statusItem;
	statusItem.Text(_(L"Audio status"));
	statusItem.Click([](const auto&, const auto&) { ShowPlaybackStatus(); });

	MenuFlyoutItem restartItem;
	restartItem.Text(_(L"Restart Bluetooth and reconnect..."));
	restartItem.Click([](const auto&, const auto&) { PostMessageW(g_hWnd, WM_RESTARTBLUETOOTH, 0, 0); });

	MenuFlyout menu;
	menu.Items().Append(repairItem);
	menu.Items().Append(autoRepair);
	menu.Items().Append(reconnectItem);
	menu.Items().Append(restartItem);
	menu.Items().Append(statusItem);
	menu.Items().Append(settingsItem);
	menu.Items().Append(exitItem);
	menu.Opened([repairItem, reconnectItem, restartItem](const auto& sender, const auto&) {
		auto repairs = repairItem.Items();
		repairs.Clear();
		auto devices = reconnectItem.Items();
		devices.Clear();
		for (const auto& entry : g_audioPlaybackConnections)
		{
			auto session = entry.second;
			MenuFlyoutItem item;
			item.Text(session->device.Name());
			item.Click([weak = std::weak_ptr(session)](const auto&, const auto&) {
				auto current = weak.lock();
				if (!g_restartingBluetooth && current && IsCurrentSession(current))
				{
					auto device = current->device;
					CloseSession(current);
					ConnectDevice(device);
				}
			});
			devices.Append(item);

			if (session->repair)
			{
				MenuFlyoutItem repair;
				repair.Text(session->device.Name());
				repair.Click([weak = std::weak_ptr(session)](const auto&, const auto&) {
					auto current = weak.lock();
					if (!g_restartingBluetooth && current && IsCurrentSession(current) && current->repair)
						current->repair->request();
				});
				repairs.Append(repair);
			}
		}
		repairItem.IsEnabled(!g_restartingBluetooth && repairs.Size() != 0);
		reconnectItem.IsEnabled(!g_restartingBluetooth && devices.Size() != 0);
		restartItem.Text(g_restartingBluetooth ? _(L"Restarting Bluetooth...") : _(L"Restart Bluetooth and reconnect..."));
		restartItem.IsEnabled(!g_restartingBluetooth && devices.Size() != 0);
		auto menuItems = sender.template as<MenuFlyout>().Items();
		auto itemsCount = menuItems.Size();
		if (itemsCount > 0)
		{
			menuItems.GetAt(itemsCount - 1).Focus(g_menuFocusState);
		}
		g_menuFocusState = FocusState::Unfocused;
	});
	menu.Closed([](const auto&, const auto&) {
		ShowWindow(g_hWnd, SW_HIDE);
	});

	g_xamlMenu = menu;
}

void SetDeviceStatus(DeviceInformation const& device, std::wstring_view text, DevicePickerDisplayStatusOptions options)
{
	try
	{
		g_devicePicker.SetDisplayStatus(device, winrt::hstring(text), options);
	}
	CATCH_LOG();
}

bool IsCurrentSession(Session const& session)
{
	auto it = g_audioPlaybackConnections.find(session->id);
	return it != g_audioPlaybackConnections.end() && it->second == session;
}

void CloseSession(Session session)
{
	if (!IsCurrentSession(session))
		return;

	g_audioPlaybackConnections.erase(session->id);
	session->stateChanged.revoke();
	session->repair.reset();
	if (auto connection = std::exchange(session->connection, nullptr))
	{
		try
		{
			connection.Close();
		}
		CATCH_LOG();
	}
	if (!g_audioPlaybackConnections.contains(session->id))
		SetDeviceStatus(session->device, {}, DevicePickerDisplayStatusOptions::None);
}

void UpdatePlaybackState(Session const& session)
{
	auto state = session->connection.State();
	if (state == AudioPlaybackConnectionState::Opened)
	{
		if (session->phase != PlaybackPhase::Opened)
		{
			session->phase = PlaybackPhase::Opened;
			if (g_hWnd)
			{
				try
				{
					session->repair = std::make_unique<AudioRepair::Monitor>(session->id, g_hWnd, WM_AUDIOREPAIR, g_autoRepair);
				}
				CATCH_LOG();
			}
			SetDeviceStatus(session->device, _(L"Connected"), DevicePickerDisplayStatusOptions::ShowDisconnectButton);
		}
	}
	else if (session->phase == PlaybackPhase::Opened)
	{
		CloseSession(session);
	}
	else if (session->phase == PlaybackPhase::Opening)
	{
		// OpenAsync can succeed before Windows reports the first Opened state.
		session->phase = PlaybackPhase::WaitingForDevice;
		SetDeviceStatus(session->device, _(L"Waiting for device to open audio"), DevicePickerDisplayStatusOptions::ShowDisconnectButton);
	}
}

winrt::fire_and_forget OnConnectionStateChanged(winrt::apartment_context ui, std::weak_ptr<PlaybackSession> weak)
{
	try
	{
		co_await ui;
		auto session = weak.lock();
		if (session && IsCurrentSession(session) && session->phase != PlaybackPhase::Opening)
			UpdatePlaybackState(session);
	}
	CATCH_LOG();
}

winrt::fire_and_forget ConnectDevice(DeviceInformation device)
{
	if (!device || g_shuttingDown)
		co_return;

	Session session;
	std::wstring error = _(L"Unknown error");
	try
	{
		session = std::make_shared<PlaybackSession>(PlaybackSession{ std::wstring(device.Id()), device });
		std::erase(g_lastDevices, session->id);
		if (!g_audioPlaybackConnections.emplace(session->id, session).second)
			co_return;

		SetDeviceStatus(device, _(L"Connecting"), DevicePickerDisplayStatusOptions::ShowProgress | DevicePickerDisplayStatusOptions::ShowDisconnectButton);
		session->connection = AudioPlaybackConnection::TryCreateFromId(session->id);
		if (session->connection)
		{
			session->stateChanged = session->connection.StateChanged(winrt::auto_revoke,
				[ui = winrt::apartment_context(), weak = std::weak_ptr(session)](auto const&, auto const&) {
					OnConnectionStateChanged(ui, weak);
				});

			co_await session->connection.StartAsync();
			if (!IsCurrentSession(session))
				co_return;
			auto result = co_await session->connection.OpenAsync();
			if (!IsCurrentSession(session))
				co_return;

			switch (result.Status())
			{
			case AudioPlaybackConnectionOpenResultStatus::Success:
				UpdatePlaybackState(session);
				co_return;
			case AudioPlaybackConnectionOpenResultStatus::RequestTimedOut:
				error = _(L"The request timed out");
				break;
			case AudioPlaybackConnectionOpenResultStatus::DeniedBySystem:
				error = _(L"The operation was denied by the system");
				break;
			case AudioPlaybackConnectionOpenResultStatus::UnknownFailure:
				winrt::check_hresult(result.ExtendedError());
				break;
			}
		}
	}
	catch (winrt::hresult_error const& ex)
	{
		wchar_t code[16];
		swprintf_s(code, L" (0x%08X)", static_cast<uint32_t>(ex.code()));
		error = std::wstring(ex.message()) + code;
		LOG_CAUGHT_EXCEPTION();
	}

	if (!session || IsCurrentSession(session))
	{
		if (session)
			CloseSession(session);
		if (!session || !g_audioPlaybackConnections.contains(session->id))
			SetDeviceStatus(device, error, DevicePickerDisplayStatusOptions::ShowRetryButton);
	}
}

winrt::fire_and_forget RestoreDevice(std::wstring id)
{
	try
	{
		auto device = co_await DeviceInformation::CreateFromIdAsync(id);
		if (!g_restartingBluetooth && std::erase(g_lastDevices, id) && device && !g_shuttingDown)
			ConnectDevice(device);
	}
	CATCH_LOG();
}

winrt::fire_and_forget RestartBluetoothAndReconnect()
{
	if (g_shuttingDown || g_restartingBluetooth || g_audioPlaybackConnections.empty())
		co_return;

	g_restartingBluetooth = true;
	auto finish = wil::scope_exit([] {
		g_restartingBluetooth = false;
		if (g_exitAfterBluetoothRestart)
			PostMessageW(g_hWnd, WM_CLOSE, 0, 0);
		else
		{
			g_bluetoothRestartTargets.clear();
			if (g_reconnect && !g_lastDevices.empty())
				PostMessageW(g_hWnd, WM_CONNECTDEVICE, 0, 0);
		}
	});
	if (MessageBoxW(g_hWnd,
		_(L"This briefly disconnects all Bluetooth devices on this PC. Turn Bluetooth off and back on, then reconnect the current audio sources?"),
		_(L"Restart Bluetooth and reconnect?"), MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES)
		co_return;

	std::wstring error;
	winrt::Windows::Devices::Radios::Radio radio{ nullptr };
	try
	{
		radio = co_await BluetoothRecovery::FindActiveRadio();
		if (g_exitAfterBluetoothRestart || g_shuttingDown || g_audioPlaybackConnections.empty())
			co_return;
		for (auto const& entry : g_audioPlaybackConnections)
			g_bluetoothRestartTargets.push_back(entry.first);
		while (!g_audioPlaybackConnections.empty())
			CloseSession(g_audioPlaybackConnections.begin()->second);
		co_await BluetoothRecovery::RestartRadio(radio);
	}
	catch (winrt::hresult_error const& ex)
	{
		error = ex.message();
	}

	// Even if Windows refused the Off request, restore sessions that we already released.
	try
	{
		if (!g_bluetoothRestartTargets.empty() && !g_exitAfterBluetoothRestart && !g_shuttingDown &&
			radio.State() == winrt::Windows::Devices::Radios::RadioState::On)
		{
			auto sources = co_await BluetoothRecovery::WaitForSources(g_bluetoothRestartTargets);
			if (g_exitAfterBluetoothRestart || g_shuttingDown)
				co_return;
			auto pending = g_bluetoothRestartTargets;
			for (auto const& source : sources)
			{
				if (std::erase(pending, std::wstring(source.Id())))
					ConnectDevice(source);
			}
			if (!pending.empty())
				error += _(L"\nSome audio sources have not returned. Select them in the device picker when available.");
		}
	}
	catch (winrt::hresult_error const& ex)
	{
		error += L"\n";
		error += ex.message();
	}
	if (!error.empty() && !g_shuttingDown && !g_exitAfterBluetoothRestart)
		MessageBoxW(g_hWnd, error.c_str(), _(L"Bluetooth recovery"), MB_OK | MB_ICONWARNING);
}

winrt::fire_and_forget OnPickerSelection(winrt::apartment_context ui, DeviceInformation device, bool disconnect)
{
	try
	{
		co_await ui;
		if (!device || g_shuttingDown || g_restartingBluetooth)
			co_return;

		if (disconnect)
		{
			std::wstring id(device.Id());
			std::erase(g_lastDevices, id);
			auto it = g_audioPlaybackConnections.find(id);
			if (it != g_audioPlaybackConnections.end())
				CloseSession(it->second);
			else
				SetDeviceStatus(device, {}, DevicePickerDisplayStatusOptions::None);
		}
		else
			ConnectDevice(device);
	}
	CATCH_LOG();
}

void SetupDevicePicker()
{
	g_devicePicker = DevicePicker();
	winrt::check_hresult(g_devicePicker.as<IInitializeWithWindow>()->Initialize(g_hWnd));

	g_devicePicker.Filter().SupportedDeviceSelectors().Append(AudioPlaybackConnection::GetDeviceSelector());
	g_devicePicker.DevicePickerDismissed([](const auto&, const auto&) {
		SetWindowPos(g_hWnd, nullptr, 0, 0, 0, 0, SWP_NOZORDER | SWP_HIDEWINDOW);
	});
	winrt::apartment_context ui;
	g_devicePicker.DeviceSelected([ui](const auto&, const auto& args) {
		OnPickerSelection(ui, args.SelectedDevice(), false);
	});
	g_devicePicker.DisconnectButtonClicked([ui](const auto&, const auto& args) {
		OnPickerSelection(ui, args.Device(), true);
	});
}

void SetupSvgIcon()
{
	auto hRes = FindResourceW(g_hInst, MAKEINTRESOURCEW(1), L"SVG");
	FAIL_FAST_LAST_ERROR_IF_NULL(hRes);

	auto size = SizeofResource(g_hInst, hRes);
	FAIL_FAST_LAST_ERROR_IF(size == 0);

	auto hResData = LoadResource(g_hInst, hRes);
	FAIL_FAST_LAST_ERROR_IF_NULL(hResData);

	auto svgData = reinterpret_cast<const char*>(LockResource(hResData));
	FAIL_FAST_IF_NULL_ALLOC(svgData);

	const std::string_view svg(svgData, size);
	const int width = GetSystemMetrics(SM_CXSMICON), height = GetSystemMetrics(SM_CYSMICON);

	g_hIconLight = SvgTohIcon(svg, width, height, { 0, 0, 0, 1 });
	g_hIconDark = SvgTohIcon(svg, width, height, { 1, 1, 1, 1 });
}

void UpdateNotifyIcon()
{
	DWORD value = 0, cbValue = sizeof(value);
	LOG_IF_WIN32_ERROR(RegGetValueW(HKEY_CURRENT_USER, LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)", L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &cbValue));
	g_nid.hIcon = value != 0 ? g_hIconLight : g_hIconDark;

	if (!Shell_NotifyIconW(NIM_MODIFY, &g_nid))
	{
		if (Shell_NotifyIconW(NIM_ADD, &g_nid))
		{
			FAIL_FAST_IF_WIN32_BOOL_FALSE(Shell_NotifyIconW(NIM_SETVERSION, &g_nid));
		}
		else
		{
			LOG_LAST_ERROR();
		}
	}
}
