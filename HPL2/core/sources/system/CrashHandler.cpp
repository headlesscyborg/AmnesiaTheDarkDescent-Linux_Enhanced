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

#include "system/CrashHandler.h"
#include "system/String.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <exception>

#if !defined(WIN32)
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <execinfo.h>
#endif

namespace hpl {

	//-----------------------------------------------------------------------

	//Everything the signal handler touches is kept in plain buffers, since
	//allocating or locking inside a signal handler can deadlock.
	static char gsCrashWhat[64] = "";
	static char gsCrashName[256] = "";
	static char gsCrashLogFile[1024] = "";
	static bool gbHandlerInstalled = false;

	//-----------------------------------------------------------------------

	static void CopyToBuffer(char* apDest, size_t alDestSize, const char* apSrc)
	{
		if(apSrc==NULL)
		{
			apDest[0] = '\0';
			return;
		}

		strncpy(apDest, apSrc, alDestSize-1);
		apDest[alDestSize-1] = '\0';
	}

	//-----------------------------------------------------------------------

	void SetCrashContext(const char* asWhat, const char* asName)
	{
		CopyToBuffer(gsCrashWhat, sizeof(gsCrashWhat), asWhat);
		CopyToBuffer(gsCrashName, sizeof(gsCrashName), asName);
	}

	void ClearCrashContext()
	{
		gsCrashWhat[0] = '\0';
		gsCrashName[0] = '\0';
	}

	void SetCrashLogFile(const tWString& asFile)
	{
		CopyToBuffer(gsCrashLogFile, sizeof(gsCrashLogFile), cString::To8Char(asFile).c_str());
	}

	//-----------------------------------------------------------------------

	cCrashContextScope::cCrashContextScope(const char* asWhat, const char* asName)
	{
		CopyToBuffer(msPrevWhat, sizeof(msPrevWhat), gsCrashWhat);
		CopyToBuffer(msPrevName, sizeof(msPrevName), gsCrashName);

		SetCrashContext(asWhat, asName);
	}

	cCrashContextScope::~cCrashContextScope()
	{
		SetCrashContext(msPrevWhat, msPrevName);
	}

	//-----------------------------------------------------------------------

#if !defined(WIN32)

	//write() may do a partial write and must not be retried blindly in a
	//handler, but looping until it stops making progress is safe enough.
	static void WriteStr(int alFd, const char* apStr)
	{
		if(alFd<0 || apStr==NULL) return;

		size_t lLen = strlen(apStr);
		while(lLen>0)
		{
			ssize_t lWritten = write(alFd, apStr, lLen);
			if(lWritten<=0) return;

			apStr += lWritten;
			lLen -= (size_t)lWritten;
		}
	}

	//-----------------------------------------------------------------------

	static const char* SignalToString(int alSignal)
	{
		switch(alSignal)
		{
		case SIGSEGV:	return "SIGSEGV (invalid memory access)";
		case SIGABRT:	return "SIGABRT (abort - usually a failed assert)";
		case SIGFPE:	return "SIGFPE (arithmetic error)";
		case SIGILL:	return "SIGILL (illegal instruction)";
		case SIGBUS:	return "SIGBUS (bad memory alignment/access)";
		default:		return "unknown signal";
		}
	}

	//-----------------------------------------------------------------------

	static void WriteCrashReport(int alFd, int alSignal)
	{
		WriteStr(alFd, "\n============================== CRASH ==============================\n");
		WriteStr(alFd, "The game was terminated by a fatal error.\n\nSignal: ");
		WriteStr(alFd, SignalToString(alSignal));
		WriteStr(alFd, "\n");

		if(gsCrashWhat[0]!='\0')
		{
			WriteStr(alFd, "While: ");
			WriteStr(alFd, gsCrashWhat);

			if(gsCrashName[0]!='\0')
			{
				WriteStr(alFd, " '");
				WriteStr(alFd, gsCrashName);
				WriteStr(alFd, "'");
			}
			WriteStr(alFd, "\n");
		}
		else
		{
			WriteStr(alFd, "While: no engine context was active (crash outside of loading)\n");
		}

		WriteStr(alFd, "\nBacktrace (innermost first):\n");

		//backtrace_symbols_fd does not allocate, unlike backtrace_symbols.
		void* pvFrames[64];
		int lFrameNum = backtrace(pvFrames, 64);
		if(lFrameNum>0)
			backtrace_symbols_fd(pvFrames, lFrameNum, alFd);
		else
			WriteStr(alFd, " <backtrace unavailable>\n");

		WriteStr(alFd, "\nResolve the addresses above with:\n"
						"  addr2line -Cfe <path to Amnesia.bin.x86_64> <address>\n");
		WriteStr(alFd, "===================================================================\n");
	}

	//-----------------------------------------------------------------------

	static void CrashSignalHandler(int alSignal)
	{
		//The report goes to the terminal and to the log, so it survives
		//even when the game was started without a visible console.
		WriteCrashReport(STDERR_FILENO, alSignal);

		if(gsCrashLogFile[0]!='\0')
		{
			int lFd = open(gsCrashLogFile, O_WRONLY | O_APPEND);
			if(lFd>=0)
			{
				WriteCrashReport(lFd, alSignal);
				close(lFd);
			}
		}

		//SA_RESETHAND restored the default handler, so re-raising gives the
		//normal termination (and keeps the core dump).
		raise(alSignal);
	}

	//-----------------------------------------------------------------------

	static void TerminateHandler()
	{
		const char* pMessage = "\n============================== CRASH ==============================\n"
								"Unhandled C++ exception - the game has to close.\n";

		WriteStr(STDERR_FILENO, pMessage);

		//Recover the exception message if there is one.
		const char* pWhat = NULL;
		try
		{
			throw;
		}
		catch(const std::exception& aException)
		{
			pWhat = aException.what();
		}
		catch(...)
		{
		}

		if(pWhat)
		{
			WriteStr(STDERR_FILENO, "Exception: ");
			WriteStr(STDERR_FILENO, pWhat);
			WriteStr(STDERR_FILENO, "\n");
		}

		if(gsCrashWhat[0]!='\0')
		{
			WriteStr(STDERR_FILENO, "While: ");
			WriteStr(STDERR_FILENO, gsCrashWhat);
			WriteStr(STDERR_FILENO, " '");
			WriteStr(STDERR_FILENO, gsCrashName);
			WriteStr(STDERR_FILENO, "'\n");
		}

		if(gsCrashLogFile[0]!='\0')
		{
			int lFd = open(gsCrashLogFile, O_WRONLY | O_APPEND);
			if(lFd>=0)
			{
				WriteStr(lFd, pMessage);
				if(pWhat)
				{
					WriteStr(lFd, "Exception: ");
					WriteStr(lFd, pWhat);
					WriteStr(lFd, "\n");
				}
				if(gsCrashWhat[0]!='\0')
				{
					WriteStr(lFd, "While: ");
					WriteStr(lFd, gsCrashWhat);
					WriteStr(lFd, " '");
					WriteStr(lFd, gsCrashName);
					WriteStr(lFd, "'\n");
				}
				close(lFd);
			}
		}

		//Turns into SIGABRT, which the signal handler reports with a backtrace.
		abort();
	}

	//-----------------------------------------------------------------------

	void SetupCrashHandler()
	{
		if(gbHandlerInstalled) return;
		gbHandlerInstalled = true;

		struct sigaction crashAction;
		memset(&crashAction, 0, sizeof(crashAction));
		crashAction.sa_handler = CrashSignalHandler;
		sigemptyset(&crashAction.sa_mask);
		//RESETHAND+NODEFER so a crash inside the handler is not swallowed.
		crashAction.sa_flags = SA_RESETHAND | SA_NODEFER;

		sigaction(SIGSEGV, &crashAction, NULL);
		sigaction(SIGABRT, &crashAction, NULL);
		sigaction(SIGFPE, &crashAction, NULL);
		sigaction(SIGILL, &crashAction, NULL);
		sigaction(SIGBUS, &crashAction, NULL);

		std::set_terminate(TerminateHandler);
	}

	//-----------------------------------------------------------------------

#else

	void SetupCrashHandler()
	{
	}

#endif

	//-----------------------------------------------------------------------
};
