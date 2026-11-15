/*
 * Copyright © 2009-2020 Frictional Games
 * Created 2026 for the unofficial Linux fork - see README.md
 * 
 * This file is part of Amnesia: The Dark Descent.
 * 
 * Amnesia: The Dark Descent is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version. 

 * Amnesia: The Dark Descent is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with Amnesia: The Dark Descent.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef HPL_CRASH_HANDLER_H
#define HPL_CRASH_HANDLER_H

#include "system/SystemTypes.h"

namespace hpl {

	//////////////////////////////////////////////////////////////////////////
	// Installs handlers for fatal signals (segfault, abort, ...) and for
	// uncaught C++ exceptions. On a crash a report with the current engine
	// context and a backtrace is written to stderr and appended to the log
	// file, instead of the process just dying silently.
	//////////////////////////////////////////////////////////////////////////

	void SetupCrashHandler();

	//Path of the file the crash report is appended to (set from SetLogFile).
	void SetCrashLogFile(const tWString& asFile);

	//////////////////////////////////////////////////////////////////////////
	// Breadcrumbs: what the engine is doing right now. Kept in a plain
	// buffer so the signal handler can read it without allocating.
	//////////////////////////////////////////////////////////////////////////

	void SetCrashContext(const char* asWhat, const char* asName);
	void ClearCrashContext();

	//Sets a context for the current scope and restores the previous one.
	class cCrashContextScope
	{
	public:
		cCrashContextScope(const char* asWhat, const char* asName);
		~cCrashContextScope();

	private:
		char msPrevWhat[64];
		char msPrevName[256];
	};
};

#endif // HPL_CRASH_HANDLER_H
