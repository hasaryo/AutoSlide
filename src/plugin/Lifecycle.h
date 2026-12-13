// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace AutoSlide::Lifecycle
{
	// Starts the strictly read-only EarlyPass background thread at SKSEPlugin_Load.
	void StartEarlyPass();

	void OnPostPostLoad();
	void OnDataLoaded();
	void OnPreLoadGame();
	void OnNewGame();
	void OnPostLoadGame();
}
