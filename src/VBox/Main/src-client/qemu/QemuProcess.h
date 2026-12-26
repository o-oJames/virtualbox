/* $Id$ */
/** @file
 * QEMU child process management for the QEMU x86-on-ARM backend.
 *
 * Launches QEMU via RTProcCreateEx() with an argument vector (never a shell
 * command string), captures its stderr into the VM log, and provides
 * wait/terminate helpers with orphan prevention.
 */

/*
 * Copyright (C) 2026 Oracle and/or its affiliates.
 *
 * This file is part of VirtualBox base platform packages, as
 * available from https://www.virtualbox.org.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation, in version 3 of the
 * License.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, see <https://www.gnu.org/licenses>.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef MAIN_INCLUDED_QemuProcess_h
#define MAIN_INCLUDED_QemuProcess_h
#ifndef RT_WITHOUT_PRAGMA_ONCE
# pragma once
#endif

#include <iprt/file.h>
#include <iprt/pipe.h>
#include <iprt/process.h>
#include <vector>
#include <VBox/com/string.h>

/**
 * QEMU child process handle.
 */
class QemuProcess
{
public:
    QemuProcess();
    ~QemuProcess();

    bool i_isRunning() const { return m_hProcess != NIL_RTPROCESS; }
    RTPROCESS i_getPid() const { return m_hProcess; }

    /**
     * Launches the QEMU process.
     *
     * @returns IPRT status code.
     * @param   pszBinary       QEMU binary path (or name to search in PATH).
     * @param   aArgs           Argument vector (excluding argv[0]).
     * @param   pszStderrLog    File to append captured stderr to.  Optional.
     */
    int i_launch(const char *pszBinary, const std::vector<com::Utf8Str> &aArgs,
                 const char *pszStderrLog);

    /**
     * Waits for the process to exit.
     *
     * @returns IPRT status code.  VERR_TIMEOUT if still running after the
     *          timeout; VINF_SUCCESS with *pStatus filled on exit.
     * @param   cTimeoutMs      How long to wait (RT_INDEFINITE_WAIT to block).
     * @param   pStatus         Where to store the exit status.  Optional.
     */
    int i_wait(RTMSINTERVAL cTimeoutMs, PRTPROCSTATUS pStatus);

    /**
     * Terminates the process if still running and reaps it.
     *
     * @returns IPRT status code.
     */
    int i_terminate();

    /**
     * Pumps any pending stderr output into the log file and the release log.
     *
     * @returns IPRT status code (VERR_BROKEN_PIPE when the child closed it).
     */
    int i_pumpStderr();

    /** Closes the stderr capture pipe and log file. */
    void i_closeStderr();

private:
    RTPROCESS   m_hProcess;
    RTPIPE      m_hStderrRead;
    RTFILE      m_hStderrLog;
};

#endif /* !MAIN_INCLUDED_QemuProcess_h */
