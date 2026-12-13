// SPDX-License-Identifier: GPL-3.0-or-later
#include "LoadGate.h"
#include "Settings.h"
#include "SkeeBridge.h"
#include "core/PathUtil.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <chrono>
#include <string>

namespace AutoSlide::LoadGate
{
	namespace
	{
		struct ProgressWindowState
		{
			HWND hwnd = nullptr;
			std::size_t completed = 0;
			std::size_t total = 0;
			std::wstring statusText;
		};

		LRESULT CALLBACK ProgressWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
		{
			if (msg == WM_NCCREATE) {
				auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
				::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
				return TRUE;
			}

			if (msg == WM_PAINT) {
				PAINTSTRUCT ps{};
				HDC hdc = ::BeginPaint(hwnd, &ps);

				RECT rc{};
				::GetClientRect(hwnd, &rc);

				HBRUSH bgBrush = ::CreateSolidBrush(RGB(28, 30, 36));
				::FillRect(hdc, &rc, bgBrush);
				::DeleteObject(bgBrush);

				auto* state = reinterpret_cast<ProgressWindowState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
				const std::wstring text = state ? state->statusText : L"AutoSlide: Building armors...";
				const std::size_t comp = state ? state->completed : 0;
				const std::size_t tot = state && state->total > 0 ? state->total : 1;

				::SetBkMode(hdc, TRANSPARENT);
				::SetTextColor(hdc, RGB(235, 238, 245));
				RECT textRc{ 16, 14, rc.right - 16, 44 };
				::DrawTextW(hdc, text.c_str(), -1, &textRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

				RECT barBg{ 16, 52, rc.right - 16, 72 };
				HBRUSH barBgBrush = ::CreateSolidBrush(RGB(52, 56, 68));
				::FillRect(hdc, &barBg, barBgBrush);
				::DeleteObject(barBgBrush);

				const int barWidth = barBg.right - barBg.left;
				const int fillWidth = static_cast<int>((static_cast<double>(comp) / static_cast<double>(tot)) * barWidth);
				RECT barFill{ barBg.left, barBg.top, barBg.left + fillWidth, barBg.bottom };
				HBRUSH fillBrush = ::CreateSolidBrush(RGB(78, 168, 222));
				::FillRect(hdc, &barFill, fillBrush);
				::DeleteObject(fillBrush);

				::EndPaint(hwnd, &ps);
				return 0;
			}

			return ::DefWindowProcW(hwnd, msg, wParam, lParam);
		}

		void PumpWin32Messages()
		{
			MSG msg{};
			while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
				if (msg.message == WM_QUIT) {
					::PostQuitMessage(static_cast<int>(msg.wParam));
					break;
				}
				::TranslateMessage(&msg);
				::DispatchMessageW(&msg);
			}
		}

		HWND CreateProgressWindow(ProgressWindowState* state)
		{
			static const wchar_t* kClassName = L"AutoSlideProgressWindowClass";
			static bool registered = false;
			HINSTANCE hInst = ::GetModuleHandleW(nullptr);

			if (!registered) {
				WNDCLASSEXW wc{};
				wc.cbSize = sizeof(wc);
				wc.lpfnWndProc = ProgressWndProc;
				wc.hInstance = hInst;
				wc.hCursor = ::LoadCursorW(nullptr, MAKEINTRESOURCEW(32514));  // IDC_WAIT
				wc.lpszClassName = kClassName;
				::RegisterClassExW(&wc);
				registered = true;
			}

			const int width = 460;
			const int height = 92;
			const int screenW = ::GetSystemMetrics(SM_CXSCREEN);
			const int screenH = ::GetSystemMetrics(SM_CYSCREEN);
			const int x = (screenW - width) / 2;
			const int y = (screenH - height) / 2;

			HWND hwnd = ::CreateWindowExW(
				WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
				kClassName,
				L"AutoSlide",
				WS_POPUP | WS_BORDER,
				x, y, width, height,
				nullptr, nullptr, hInst, state);
			if (hwnd) {
				::ShowWindow(hwnd, SW_SHOWNOACTIVATE);
				::UpdateWindow(hwnd);
			}
			return hwnd;
		}
	}

	void Wait(Scheduler& scheduler, const PreBuildStepFn& stepPreBuild)
	{
		PreBuildStatus preStatus;
		if (stepPreBuild) {
			preStatus = stepPreBuild(std::chrono::milliseconds(0));
		}

		if (preStatus.ready && !scheduler.HasGatedWork()) {
			SkeeBridge::ClearMorphCacheIfNeeded(scheduler.ConsumeReplacedAnyTri());
			return;
		}

		const auto startTime = std::chrono::steady_clock::now();
		const auto timeout = std::chrono::duration<float>(Settings::GetGateTimeoutSec());
		const auto winDelay = std::chrono::duration<float>(Settings::GetProgressWindowDelaySec());
		const bool showWin = Settings::ShowProgressWindow();

		ProgressWindowState winState;
		bool windowCreated = false;

		logs::info("LoadGate: waiting for pending armor scan/builds (gives up after {}s without progress)...", Settings::GetGateTimeoutSec());

		auto lastProgressTime = startTime;
		std::size_t lastPreCompleted = preStatus.completed;
		std::size_t lastCompleted = scheduler.GetProgress().completed;

		while (!preStatus.ready || scheduler.HasGatedWork()) {
			if (!preStatus.ready && stepPreBuild) {
				preStatus = stepPreBuild(std::chrono::milliseconds(40));
			} else {
				scheduler.WaitGated(std::chrono::milliseconds(50));
			}
			PumpWin32Messages();

			const auto now = std::chrono::steady_clock::now();
			const auto prog = scheduler.GetProgress();
			if (preStatus.completed != lastPreCompleted || prog.completed != lastCompleted) {
				lastPreCompleted = preStatus.completed;
				lastCompleted = prog.completed;
				lastProgressTime = now;
			}
			if (now - lastProgressTime >= timeout) {
				logs::warn("LoadGate: no progress for {}s; letting the game load, remaining work will finish in background", Settings::GetGateTimeoutSec());
				break;
			}

			if (showWin && now - startTime >= winDelay) {
				if (!preStatus.ready) {
					winState.completed = preStatus.completed;
					winState.total = preStatus.total;
					winState.statusText = preStatus.statusText.empty()
						? L"AutoSlide: Scanning armor meshes..."
						: preStatus.statusText;
				} else {
					winState.completed = prog.gatedCompleted;
					winState.total = prog.gatedTotal;
					winState.statusText = L"AutoSlide: Building armors (" +
					                      std::to_wstring(prog.gatedCompleted) + L" / " + std::to_wstring(prog.gatedTotal) + L")" +
					                      (prog.currentSetName.empty() ? L"" : (L" - " + PathUtil::Utf8ToWide(prog.currentSetName)));
				}

				if (!windowCreated) {
					winState.hwnd = CreateProgressWindow(&winState);
					windowCreated = true;
				}
				if (winState.hwnd) {
					::InvalidateRect(winState.hwnd, nullptr, FALSE);
					::UpdateWindow(winState.hwnd);
				}
			}
		}

		if (winState.hwnd) {
			::DestroyWindow(winState.hwnd);
			PumpWin32Messages();
		}

		const auto prog = scheduler.GetProgress();
		SkeeBridge::ClearMorphCacheIfNeeded(scheduler.ConsumeReplacedAnyTri());
		logs::info("LoadGate: finished wait after {:.1f}s (armor {}/{}, all {}/{}, succeeded={}, failed={})",
			std::chrono::duration<float>(std::chrono::steady_clock::now() - startTime).count(),
			prog.gatedCompleted, prog.gatedTotal, prog.completed, prog.total, prog.succeeded, prog.failed);
	}
}
